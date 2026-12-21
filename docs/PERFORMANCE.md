# Performance measurement and the renderer roadmap

This page covers what the port measures about frame pacing and renderer work, how to compare two builds on the same
scene, what Lot 1 of the Graphics & Performance update found and changed, what Lot 2 (render thread, frame queue,
low-latency presentation, frame rate limit) implements, Lot 3 (resource workers, shader cache, copy accounting), and
Lot 4 (the Vulkan build and metric corrections, resource job accounting and admission, the geometry pipeline analysis),
and Lot 4B (async texture preparation removed, Performance optimizations, World Detail).

## Continuous 3D

Development builds, the launcher and packaged runs use the usual image cache and detail selection by default.
`JPT_CONTINUOUS_3D=1` enables experimental selection on modern hardware renderers. It keeps original meshes
for eligible instances, including hardware-capable movable meshes, and traverses groups without using group
images. Authored billboards keep their facing behavior. Software rendering keeps its usual path.

The experiment checks descendant ranges separately for objects and shadows and limits occlusion proxies to
static meshes with opaque coverage. Small colour-keyed faces retain their texture and can use generated
mipmaps on compatible rasters. These changes can increase CPU time and have no confirmed effect on pop-in.

`POPIN-RENDER-C6A94E` checks cutout coverage and blended depth in separate frames on Direct3D 11 and Vulkan.
It checks both ambient occlusion states for depth. These synthetic pixel checks are separate from the level data.

The `POPIN-ISOLATION-C7E4B9` test filter requires a local Industrial Jungle GRF for its offscreen checks.
Direct3D 11 WARP and Vulkan read back 320 × 240 wireframes of the three trees and eight small props at
recorded camera poses. The checks compare projected landmarks, report bounds and use a 12× crop for the
small props. They exercise the host geometry path with a diagnostic projection. They do not replay retail
visibility, cache generation, terrain, alpha-tested foliage or a complete gameplay frame.

## What is measured

`src/host/frame_metrics.c` is shared by every backend (D3D11, Software, Windows Vulkan, Linux Vulkan). It runs on the
guest thread and makes no device calls.

| Metric | Definition |
|---|---|
| Presented FPS | presented frames divided by the sum of their intervals. A frame is presented when the swap chain's Present succeeds. |
| Rendered FPS | frames that reached a Present call, including ones the swap chain refused (occluded, minimised). |
| Frame time | the interval between two presented frames, from the performance counter. |
| p50, p95, p99, p99.9 | nearest-rank percentiles of the frame time. Bins are 0.1 ms wide; a bin reports the mean of its own samples. Intervals of 200 ms or more are kept exactly. |
| 1% low, 0.1% low | 1000 divided by the mean frame time of the slowest ceil(1%) and ceil(0.1%) of the frames. With fewer than 100 frames, the 1% low is the single slowest frame. |
| Present wait | time the CPU spent inside the Present call: VSync, swap-chain throttling and, on Vulkan, submission and the frame fence. |
| CPU | the guest thread's time: frame time minus present wait (with a render thread, minus the wait for a queue slot instead) and minus the pacing wait (Lot 2). |
| GPU execution | time the GPU spent executing the frame's command buffers, from timestamps around them; gaps between the frame's submissions are not counted. Vulkan (Windows and Linux) measures it. D3D11 cannot separate execution from waiting in its immediate context, so it shows N/A. |
| GPU elapsed | the GPU timeline from the frame's first timestamp to its last, any time the GPU waited for the CPU in between included. It is never shorter than GPU execution and is not GPU load. D3D11: from the frame's first BeginScene or present pass to just before Present. Vulkan: the frame's first to last timestamp, gaps between its submissions included. |
| Draw calls, batches | guest DrawPrimitive calls; draws submitted to the GPU API. |
| State changes | render, stage and viewport states that changed value. "Redundant sets" set a state to the value it already had (no flush). "Batch breaks" are batches a state change ended; "same GPU state" counts breaks after which the next batch bound exactly the same D3D11 state. |
| Uploads, copies | texture uploads and their bytes (mip chains included), uploads skipped because the GPU already held that content; GPU-to-GPU copies and MSAA resolves. |
| Readbacks | GPU-to-CPU reads, their bytes, the share of those bytes inside the rectangle the CPU access asked for (D3D11 only; "n/a" elsewhere), total time, and the time spent blocked in Map. "Served without readback" counts CPU accesses satisfied from the clear colour, a capture, the front buffer copy or an untouched Lock. |
| Polygons | CPU-rasterised polygons, GPU-drawn ones, and CPU fallbacks of the GPU polygon path. |
| Caches | texture cache (existing or parked texture reused against newly created) and D3D11 state-object cache (blend, depth, rasterizer, sampler) hit rates; Vulkan reports pipeline cache hits against pipelines created. |
| Sections | per-frame terrain, physics (both skeleton steps), AI and CPU polygon time from `perf_sections.c`. |

Where it appears:

- **Normal log, at exit**: two `[perf]` lines for the session and two for gameplay. Gameplay frames are frames in a
  level, after 120 frames there; a frame interval of 1 s or more (loading, Alt+Tab, pause) is a stall: it is left out
  and the 120-frame warm-up starts again.
- **Normal log, short summary**: `[performance]` lines to judge a run on another computer. `system:` names the renderer,
  graphics card, video memory the driver lets the game use, processor, RAM, picture size and the settings that cost most,
  at the first frame and at exit. `result:` gives the gameplay's average FPS, 1% low, slowest frame, share of frames
  under 60 FPS and with memory low, and what held the frame rate: the processor (the game thread busy for 90% of the
  frame, or waiting for a render thread that is), the graphics card, or VSync or the FPS limit. It is written every five minutes
  and at exit. The lines stay in the log file; the game sends nothing.
- **`--perf-log`**: the same two lines for every 5 s window, next to the existing D3D11 `perf-detail` breakdowns.
- **F6**: off, FPS, performance overlay, off. The launcher's "Frame counter" setting still starts in FPS mode; the
  performance mode is for the session only. The overlay shows the last completed second.

GPU timestamps and the Vulkan renderer's CPU timers always run in the 64-bit host; the 32-bit host runs them only while the
F6 performance overlay is shown or `--perf-log` is given (with Vulkan, also with `JPT_VULKAN_STATS=1`). Results are
read only once the GPU has produced them: from a ring of 4 query sets with `D3D11_ASYNC_GETDATA_DONOTFLUSH` on D3D11,
and after the frame fence the Vulkan renderer already waits on. A frame whose query set is still in flight goes
untimed; nothing waits for a timestamp. When no result exists, the log and the overlay show N/A. The Software renderer
has no GPU timing.

## Comparing two builds

v0.1.4 and earlier do not have the frame metrics above, the F6 performance overlay or the `[perf]` lines. Compare
only measurements both builds produce, in the same way, and never the new lines against nothing.

**Same conditions for every run.** The same PC with nothing else running, the same game version, level and save, the
same camera position (stand still; a moving test must repeat the same walk), the same window size and display mode,
and the same launcher settings: render resolution, MSAA, ambient occlusion, texture filter, water refraction,
enhanced sky, fog, shadows, renderer. Turn VSync off: it caps the frame rate and hides CPU and GPU differences. Use the
same configuration for both builds; a RelWithDebInfo build compiles the lifted code without optimisation and is not
comparable with a Release build.

**Builds.** "Before" is v0.1.4: the published Windows release package, or a Release build of tag `v0.1.4` in a
separate worktree (`git worktree add ..\trespasser-v0.1.4 v0.1.4`, with the `game` folder and `config\local.json`
of this checkout available there). "After" is a Release build of this checkout: `.\tools\build.ps1 -Config Release`.

**Method A: an external frame-time capture (both renderers).** Use a capture tool that records every present of
`trespasser_recomp.exe`, such as CapFrameX or the Intel PresentMon capture application. Both read the presents from
Windows itself, so they measure both builds the same way and need nothing from the game.

1. Start the build, load the save, wait 10 s after the level appears.
2. Capture 60 s with the tool's hotkey.
3. Quit, and repeat steps 1-2 twice more, three captures per build.
4. Compare the tool's average FPS, 1% low and 0.1% low (or P99 and P99.9 frame time) between builds. Use the tool's
   own numbers for both builds: its definition of a 1% low can differ from the port's.

**Method B: the D3D11 `--perf-log` exit lines (D3D11 only).** Both builds write the same `perf-detail` lines at exit with
`--perf-log`, unchanged by Lot 1: `gameplay-stable frames ... average, p50, p95, p99, max, over 20/25/33 ms` and
`Present (includes the VSync wait) ...`.

1. Start each build with `--perf-log`: `.\tools\build.ps1 -Config Release -Run -GameArgs "--perf-log"` in this
   checkout and in the `v0.1.4` worktree.
2. Load the save, keep still for 60 s, quit to the desktop from the menu.
3. In `build\logs\trespasser_recomp_NNN.log`, compare the `gameplay-stable frames` line of both builds. Three runs
   per build.

**Reading the results.** A difference smaller than the spread between runs of the same build is not a result. The new
`[perf] gameplay` lines and the F6 overlay are for comparing builds from Lot 1 onwards, where both sides have them.

## Lot 1: findings and changes

Measured before (logs 217-228, recorded with `--perf-log`):

- About 45 D3D11 draws per frame at about 0.11 ms of submission: batching is not the CPU bottleneck.
- Guest code (physics, scene, culling) was about 15 ms of a 22 ms frame.
- CPU polygons were about 6 ms after the GPU polygon path, and the CPU composite was about 1.2 ms.
- ASSAO Medium was about 4.6 ms of GPU time.
- Readbacks were mostly removed already: deferred page-guarded Locks, store-only callers, regional captures, and
  polygon readbacks limited to their box.

Changes in Lot 1:

- **Frame metrics, overlay and log summary.** Every backend now reports the same pacing and work numbers (above).
- **Readback pack pass limited to the readback box.** `map_target` drew the RGB565 pack over the whole target even
  when only a box was copied out, including for every per-polygon readback (`readback_region`). It now scissors the
  pass to the box. The staging copy and the pixels read are unchanged.
- **Rasterizer state cache.** A biased rasterizer state was keyed by bias step only, so every lookup called `GetDesc`.
  When the depth function changed direction, the state was destroyed and created again. The key now holds the
  direction, which is the only part of `ZFUNC` the bias depends on (`host_tests` checks this).
- **Overlay view reuse.** The DIB present path created a render target view on the back buffer every frame the
  overlay was drawn. It now reuses the presenter's cached view, which a resize already releases.
- **New counters** for redundant state sets, batch breaks to the same GPU state, texture and state-object cache hits,
  upload and copy bytes, and readback bytes against the asked rectangle. These give Lots 2-4 their baseline.

No FPS change is claimed until runs of the comparison procedure above show one.

## Lot 2: render thread, frame queue and low latency

Lot 2 is opt-in (Graphics page: Threaded rendering, Frame queue, Low latency mode, Frame rate limit; docs\LAUNCHER.md).
With Threaded rendering Off and the other three at their defaults, the renderers run exactly as in Lot 1.

### What runs where

- **Render queue** (`src/common/jpt_render_queue.c`, both hosts). A ring of 8 fixed-size packets (96 bytes each, copied
  by value, no allocation per packet) and one render thread. The guest thread submits, the render thread executes in
  submission order, and completions come back to the guest thread in order from submit, poll and drain. A frame packet
  waits (condition variable, no spinning) while the Frame queue's number of frames is pending; a drain waits until the
  render thread is idle and is counted by reason. A render thread that cannot start, or a packet that fails fatally,
  leaves a working queue that executes on the guest thread (the synchronous fallback); nothing queued is dropped.
- **Direct3D 11** (`src/host/ddraw/d3d11_render_thread.c`). Every renderer call goes through the recording context: a
  deferred context while threaded, the immediate one otherwise. At Present the deferred context is closed into a command
  list and queued with the Present; the render thread runs `ExecuteCommandList`, `Present` and the timestamp reads. The
  existing batching is unchanged: a command list holds the same ~55 draws a frame the batching already produces, not
  the game's ~4,500 DrawPrimitive calls. Command lists keep their resources referenced, so a texture or target released
  by the game stays alive until the list that uses it has run; `UpdateSubresource` and `Map(DISCARD)` copy their data
  into the list, so a later change never reaches an earlier draw.
- **Vulkan** (`src/vulkan/vk_renderer.c`, `vk_swapchain.c`; Windows and Linux). The guest thread records the frame's
  command buffer as before; the render thread owns `vkQueueSubmit` and `vkQueuePresentKHR`. The swap chain image is
  acquired just before the frame's last pass, once the render thread has presented the frames before it (the swap chain
  and queue are externally synchronised). A frame slot is reused only after its previous submission ran. With two frame
  slots, one frame is queued for the render thread at most.
- **Frame pacing** (`src/host/frame_pacing.c`). At the end of each frame, after Present (or after queuing it) and before
  the game goes on to sample input: the Low latency wait, then the Frame rate limit (a deadline on a high-resolution
  waitable timer; a late frame restarts the schedule instead of bursting). With VSync on, a limit at or above the refresh
  rate adds no second wait.

### What stays synchronous, and why

The guest thread takes the immediate context (Direct3D 11) or the queue (Vulkan) only after the render thread has
executed everything before; the recording resumes at the next scene, batch, clear or present pass.

| Operation | Why |
|---|---|
| Render target and front-buffer readbacks (`Map(READ)`), pixel calibration, CPU-polygon box reads | the CPU needs the GPU's pixels; the pack and copy are recorded first, so the read sees every earlier draw |
| Swap chain resize and recreation, device loss and release | the back buffers and device must be idle |
| HD video frames (`video_hd`) | they draw and present through their own swap chain on the immediate context |
| Vulkan mid-frame flushes, one-shot copies, `vkDeviceWaitIdle` users | the queue is externally synchronised |
| Software renderer | no GPU recording |

Lot 1's readback avoidance (deferred page-guarded Locks, store-only callers, regional captures) is unchanged, so these
waits stay as rare as the readbacks they guard (log 446: 0.001 MB of readback per gameplay frame).

### Low latency mode

Direct3D 11: a flip-model swap chain created with `DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT`, maximum frame
latency 1, and the wait on its object before the next frame starts; without a waitable swap chain,
`IDXGIDevice1::SetMaximumFrameLatency(1)`. Vulkan: the next frame starts once the GPU has finished the previous one
(its fence). `VK_KHR_present_id` and `VK_KHR_present_wait` are not used: `vkWaitForPresentKHR` needs the swap chain
externally synchronised with the render thread's Present, which would undo the overlap. Low latency keeps the Frame
queue at 1.

### Metrics added

The Lot 1 timing and work lines keep their shape. A third line is logged for a scope (and a ninth line shown in the F6
overlay) only when a render thread or a pacing wait was active:

| Metric | Definition |
|---|---|
| Guest thread | the frame interval minus the wait for a queue slot (threaded) or the present wait (not threaded), minus the pacing wait. This is the "CPU" value of the timing line. |
| Queue slot wait | guest thread blocked by the Frame queue (backpressure) |
| Pacing wait | Low latency wait plus Frame rate limit wait |
| Waits for an idle render thread | drains before readbacks, resizes and the other synchronous operations, with their count |
| Recording closed | `FinishCommandList` (Direct3D 11) on the guest thread |
| Render thread busy / replay / idle | the render thread's whole packet execution, its `ExecuteCommandList` part, its idle time |
| Packets pending | after each frame's submission (the executing one included), average and high water; the exit line counts every submission instead (Lot 3 corrections below) |
| Packets, packet bytes, upload data recorded | packets per frame, their bytes, and the data the recorded uploads and buffer writes carry (Lot 2 called it snapshot and counted it differently; see the Lot 3 corrections) |
| Frames on the render thread / on the guest thread | frames executed asynchronously / by the synchronous fallback |

With a render thread, **present wait** is still the time inside Present, measured on the render thread; frames count
as rendered and presented only when the render thread has called Present, never when queued. At exit the log has a
`[renderer] threaded rendering (Direct3D 11)` or `[vulkan] threaded rendering` line with totals, the waits by reason
and the fallback reason. On Linux the frame interval is still taken where the host presents (`linux_screen.c`); the
render thread's frames and Present times are added from the completions.

### Comparing Lot 1 and Lot 2

Reference: log 446 (Lot 1, Release clang-cl x86, RTX 4070, Direct3D 11, English 1.0.116, Beach, 2560x1440 internal on
a 1920x1080 60 Hz monitor, borderless, VSync On, Nearest, MSAA 1x, AO Off, water refraction and enhanced sky On,
Movement Speed 5x, Jump Height 2x, Invulnerability): 5362 gameplay frames, 53.2 FPS, 18.81 ms average, p50 16.66,
p95 31.74, p99 34.04, p99.9 36.90, 1% low 27.6 FPS, 0.1% low 21.2 FPS, CPU 16.38 ms, present wait 2.43 ms, GPU
elapsed 10.60 ms.

Same build, save, route, settings and cheats for every run; `--perf-log`; three runs per configuration; quit from the
menu so the exit summary is written.

- **A. VSync On, Frame rate limit Unlimited** (reproduces log 446): Threaded rendering Off, then On (Frame queue 1),
  then On (Frame queue 2).
- **B. VSync Off, Frame rate limit Unlimited** (rendering throughput): the same three.
- Optional: Low latency mode On with Threaded rendering On, VSync On.

Compare the `[perf] gameplay` timing line (FPS, average, p95, p99, 1% and 0.1% lows, CPU = guest thread, present
wait), the third `[perf] gameplay` line (queue slot wait, waits for an idle render thread, render thread busy, queue
depth), the exit `threaded rendering` line, and `address space ... in use (peak ...)` for memory. A difference smaller
than the spread between runs of one configuration is not a result. No gain is claimed before these runs exist.

### Lot 2 reference runs (logs 447 and 448)

Same machine, build configuration (Release, clang-cl x86), save, route and settings as log 446: RTX 4070, Direct3D 11,
English 1.0.116, Beach, 2560x1440 internal, VSync On at 60 Hz, MSAA 1x, AO Off, Nearest, water refraction and enhanced
sky On, Frame rate limit Unlimited, Low latency Off, Movement Speed 5x, Jump Height 2x, Invulnerability. The numbers are
the `[perf] gameplay` lines at exit; they are single observational runs with a moving player, not controlled
benchmarks, so they show no gain or loss between the three builds.

| | 446 (Lot 1) | 447 (Lot 2, threaded Off) | 448 (Lot 2, threaded On, queue 2) |
|---|---|---|---|
| Gameplay frames / seconds | 5362 / 100.8 | 5099 / 89.3 | 4590 / 81.6 |
| FPS / average | 53.2 / 18.81 ms | 57.1 / 17.52 ms | 56.2 / 17.79 ms |
| p95 / p99 / p99.9 | 31.74 / 34.04 / 36.90 | 30.05 / 32.95 / 37.40 | 30.85 / 33.05 / 35.56 |
| 1% low / 0.1% low | 27.6 / 21.2 FPS | 25.8 / 13.4 FPS | 28.2 / 20.0 FPS |
| CPU (guest thread) | 16.38 ms | 14.36 ms | 15.80 ms |
| Present wait | 2.43 ms | 3.16 ms | 11.95 ms (on the render thread) |
| GPU elapsed | 10.60 ms | 12.86 ms | 12.81 ms |
| CPU polygons | 3.60 ms | 3.17 ms | 3.50 ms |
| Texture uploads | 1.005 MB, 0.51 ms | 1.074 MB, 0.45 ms | 1.246 MB, 0.41 ms |
| GPU copies | 1.39, 19.08 MB | 1.34, 18.46 MB | 1.42, 19.57 MB |
| Address space peak | 1336 MB | 1345 MB | 1371 MB |

Log 448 also reports: queue slot wait 1.99 ms, render thread busy 11.97 ms and idle 5.82 ms, recording closed 0.02 ms,
replay 0.01 ms, 4.447 MB "snapshot" per frame, 5085 frames on the render thread and none on the guest thread, no
fallback, no failed D3D call, a normal exit. 447 and 448 differ in route length and in how often the CPU polygon path ran,
which moves the CPU and frame times more than any setting did.

What these runs establish:

- The game is CPU-bound on the guest thread (14-16 ms of a 16.7 ms VSync interval, with frequent 25-33 ms frames).
  Threaded rendering takes Present and the driver's submission off that thread; the guest thread's own work did not
  shrink, and with VSync the render thread mostly waits in Present (11.95 ms).
- Batching is already efficient: about 4,250 legacy DrawPrimitive calls become about 62 D3D11 draws, 46-49 texture array
  pages hold every texture, and the texture and state caches hit 100%. 6.2 batches per frame end because 16 arrays are
  bound.
- Texture work on the guest thread is small on average and concentrated in spikes: 0.41 ms per frame (p95 1.75 ms); over
  the 448 session, mipmap builds 831 ms, row conversion 334 ms, change hashes 326 ms, alpha scans 160 ms and
  UpdateSubresource 608 ms.
- The GPU copies (19-20 MB per frame) are GPU-to-GPU and are counted at their full size; they cost the GPU well under a
  millisecond at this resolution and nothing on the CPU (below).

### Corrections to the Lot 2 metrics

- **Legacy D3D11 breakdown.** The `gameplay-stable frame breakdown` subtracted every host row, Present included, from
  the frame interval to get "guest and everything else". With a render thread, Present runs beside the guest thread, so
  log 448's 4.93 ms there is wrong (the real guest thread time was 15.80 ms). Now, when frames run on the render
  thread, Present is listed as "present on the render thread (beside the guest thread)" and is not subtracted; the
  guest thread's waits for the render thread (queue slot and idle waits) are subtracted instead and get their own row.
  The `per frame ms` line labels Present the same way. Without a render thread nothing changes, so these lines stay
  comparable with logs 217-447.
- **Queue high water.** The exit line's `high 3` and the per-frame line's `high 2` measure different things, both
  correctly: the exit line counts every packet pending when any packet is submitted (frame packets and the extra command
  lists a readback or resize submits before it waits, the executing one included); the `[perf]` line samples the packets
  pending right after each frame's submission. With Frame queue 2, a readback's command list submitted behind two frames
  makes 3. The lines now say so ("packets pending at any submission", "packets pending after a frame's submission"), and
  `resource_tests` reproduces both values.
- **"Snapshot" bytes.** Lot 2 counted `rows x source pitch` for each boxed UpdateSubresource (a CPU composite box a few
  pixels wide counted whole 5 KB rows of the 2560-pixel surface) and nothing for whole-subresource updates (every mipmap
  level of a texture upload). Neither is what the runtime or driver copies. The value is now the data each call carries
  (box texels, whole levels, buffer bytes), named "upload data recorded", and split into geometry, textures, CPU pixels
  and other in the new resources line. Lot 2's 4.4 MB per frame is not comparable with the new value.

## Lot 3: resource workers, shader cache and copy accounting

The texture preparation below and its setting were removed in Lot 4B (see there); the worker pool, shader cache and
copy accounting remain.

Lot 3 keeps Lot 2's render thread and queue and adds resource preparation beside the guest thread. Its two settings are
on the Graphics page: **Async resource preparation** (Off by default, experimental) and **Shader cache** (On by default;
the Vulkan pipeline cache was already always on). docs\LAUNCHER.md describes both.

### Resource workers

`src/common/jpt_worker_pool.c` is a bounded pool shared by both hosts: one to three threads (logical processors minus
three, for the guest, render and audio threads; below normal priority on Windows), at most 64 queued or running jobs,
FIFO order, optional deduplication by key, cancellation of a job not yet started, and `jpt_wp_wait`, which runs a job no
worker has started on the waiting thread instead of waiting for a free worker. It never runs guest code; a job touches
only memory its owner gave it. `src/host/resource_workers.c` owns the process's pool; `main.c` (Windows) and
`linux_vulkan.c` start it when the setting is on and a hardware renderer is chosen.

### Texture preparation

`src/host/texture_prep.c`, used by the Direct3D 11 renderer, the Windows Vulkan renderer and the Linux Vulkan path:

1. When the game finishes writing a texture (Unlock, Blt or Load), and its next upload will send the whole texture with
   generated mipmaps (a non-dynamic, mipmapped texture: the case that costs 0.2 ms each), the rows are copied into a
   snapshot and a job converts them to BGRA (RGB565, XRGB1555, ARGB1555, ARGB4444, PAL8 with its palette, colour keys),
   classifies alpha, builds the mipmaps and computes the change hash, with the same functions the renderer calls.
2. When the renderer uploads the texture, the result is used only if the parameters (size, levels, format, palette,
   colour key) are equal and the texture's rows are byte for byte the snapshot (a `memcmp`, a few microseconds). A job
   not finished yet is waited for, or run on the guest thread when no worker has started it. Anything else (written
   again, palette or key changed, demoted to dynamic, adopted from the parked textures) drops the job and the upload
   prepares the texture on the guest thread exactly as before.
3. The upload itself (UpdateSubresource or the Vulkan staging copy) stays on the guest thread at the same point in the
   command stream, so texture updates keep their order against earlier draws. Region updates of dynamic textures (water,
   terrain shadows, impostors) are not prepared ahead: they are small and mostly UpdateSubresource.
4. Lifetime: 32 entries and 24 MB at most, counting the buffers of every job and the ones kept for reuse (refused jobs
   fall back), a destroyed surface cancels or orphans its job (freed when the worker finishes), and a device loss,
   renderer shutdown or level change drops every job.
5. What is eligible: only whole uploads of non-dynamic mipmapped textures, about 1.2 per gameplay frame in log 448
   (5683 re-uploads and 1628 new textures over the session, 1.3 s of the 2.2 s of texture preparation). Region updates
   of dynamic textures (35202, mostly UpdateSubresource) and textures without mipmaps stay on the game thread. A job
   helps only when the upload comes after the game wrote the texture; the resources line shows how many were finished in
   time, waited for, or run on the game thread at upload, so the overlap is measured, not assumed. The game thread still
   copies the 16-bit rows at submit and compares them at upload: two passes over half the bytes the conversion writes,
   against conversion, alpha scan, mipmaps and hash.

GPU mipmap generation (`GenerateMips`, a box filter) was not adopted: the port's mipmaps weight colour by alpha and keep
the coverage of binary-alpha textures, which a box filter does not reproduce. The CPU implementation stays the only one.

### Shaders and pipelines

| Path | Before Lot 3 | Lot 3 |
|---|---|---|
| Direct3D 11 renderer (20 shaders) | compiled from HLSL with D3DCompile at every device creation, one after another | loaded from `cache\d3d11_shaders.cache` when its fingerprint matches; otherwise compiled side by side on the workers (or one after another without them) and saved |
| Direct3D 11 bump, video, ASSAO shaders | compiled at first use | unchanged |
| Vulkan (31 SPIR-V modules) | precompiled, embedded | unchanged (no runtime compilation was added) |
| Vulkan world pipelines (one per fixed-function key) | created at the first draw that needs one, inside the frame | keys used in earlier sessions are created at renderer start: on the workers, or, without them, on the guest thread only when the driver cache loaded warm; a draw whose pipeline is still being created waits for (or runs) that job; never a skipped draw |
| Vulkan pipeline cache | `VkPipelineCache` saved at shutdown, header checked against vendor, device and cache UUID | the same cache, now also checked against the driver version, the SPIR-V bundle hash, the renderer's cache ABI and a checksum of the whole file |

The cache files share one format (`src/common/jpt_blob_cache.c`): a fingerprint, a size table, the blobs and a
checksum, written to a temporary file and renamed over the old one, at most 32 MB. A missing, truncated, damaged,
oversized or foreign file is rejected whole and rebuilt. The D3D11 fingerprint covers the HLSL, entry points, profiles,
flags, the cache ABI and the size and time stamp of `d3dcompiler_47.dll`. Direct3D 11 has no driver pipeline cache like
Vulkan's: this caches only the compiler's bytecode. Every file lives under `user_data\cache`, never in the game folder.

The log says which path ran: `[d3d11] 20 shaders loaded from the shader cache in N ms (warm cache)` or `20 shaders
compiled in N ms on K threads (reason)`; `[vulkan] pipeline cache: loaded (N bytes, warm cache)` or `no cache file
(0 bytes, cold cache)`; `pipelines from earlier sessions: N of M started ...`; and at exit how many pipelines came from
that list and how many were created at their first draw inside a frame, with their time.

An RT64-style general shader for draws whose specialised pipeline is not ready was not needed: Vulkan world pipelines
differ only in fixed-function state (blend, depth, cull, topology) over four fragment shaders, so there is nothing to
specialise; prewarming and the driver cache remove the first-use creation instead.

### Direct3D 11 texture arrays

A batch binds at most 16 texture array pages. Pages were 64 slices for every size, so the 46-49 pages of log 448
included three each for 8x8, 16x16 and 32x32 textures. Pages of textures up to 32x32 now hold 256 slices and up to 64x64
128 (a 32x32 page with mipmaps is 1.4 MB; a 64x64 page 2.8 MB), larger ones 64 as before. This leaves about 7 fewer
pages in a Beach session for a few MB of video memory and no address space (DEFAULT textures are not mapped into the
process). The effect shows in `batches ended by: 16 texture arrays full` and `texture arrays: N pages` of the next log;
no change is claimed before that.

### Copies

What the 19-20 MB of "GPU copies" per frame in logs 446-448 are, now counted by kind in the resources line:

| Copy | Per frame (2560x1440) | Kept? |
|---|---|---|
| Presented-picture history (`keep_last_frame`) | 1 x 14.06 MB | Kept. It serves the game's rare front-buffer read (one per session in logs 447 and 448), which can come after the next frame has started drawing into the same target; a copy-on-write (the idea of UnleashedRecomp's copy bypass) would copy at that first write, which happens every frame, so it saves nothing. It is a GPU-to-GPU copy recorded once per frame: no CPU time and well under a millisecond of GPU time. |
| Water refraction scene copy | 0.38 x 14.06 MB | Kept: sampling the target being drawn would be a feedback loop. Once per frame, at the first water batch. |
| MSAA resolve before presentation | 0 at MSAA 1x | Kept: required. |
| Texture moves (a texture becoming dynamic) | rare | Kept. |

CPU-side copies: the CPU composite uploads, texture rows and geometry are now reported as "upload data recorded" by kind
(the corrected Lot 2 "snapshot"). The texture snapshot Lot 3 adds costs one copy of the 16-bit rows per prepared texture
(128 KB for 256x256) and one comparison at upload.

### Vulkan bindless textures

Optional, Off by default (Graphics page: Bindless textures, Vulkan only). The conventional path is unchanged and stays
the default; Direct3D 11 has no bindless and none is advertised.

- **Detection** (`vk_context.c`): a Vulkan 1.2 instance and device with runtime descriptor arrays, non-uniform
  sampled-image indexing, partially bound descriptors, update-after-bind sampled images and updates of unused
  descriptors while pending, and at least 256 update-after-bind sampled images (the capacity is the device limit less
  the conventional set's own 32, at most 4096). Only those five features are enabled. Otherwise the log names the
  missing one and the conventional descriptors draw.
- **Shaders**: `fixed`, `water`, `sky` and `lit.frag` built a second time with `-DJPT_BINDLESS` by
  `tools/compile_vk_shaders.py` (its new `VARIANTS` list); the 31 existing modules are byte for byte the same. The
  bindless modules are created only on a device with the features. They read the texture's view at
  `nonuniformEXT(index)` from set 1; the vertex `layer` word keeps its flags and sampler bits and packs the slice in bits
  0-10 and the index in bits 11-19 and 29-31.
- **Indices**: a texture-array page or standalone image gets an index at its first bindless draw (index 0 is the fallback
  view). When the page empties or the image is destroyed, the index is retired with the frame sequence, like the image,
  and reused only once the frames that could draw with it have finished (`JPT_VK_FRAMES_IN_FLIGHT`). A full set, or a
  slice above 2047, draws that texture with the conventional per-batch descriptors (a pipeline of its own), so nothing
  is ever skipped.
- **Pipelines**: a bindless world pipeline is keyed apart (`reserved[0]` of the key) and uses a layout of set 0 (the
  conventional set, still bound for samplers, waves and the scene copy) and set 1 (the bindless set).
- **Batches** no longer end when they would need a 17th texture array; everything else that ends a batch is unchanged.

Validated headless: `vulkan_render_tests` draws 40 textures (32 array pages and 4 standalone images, some destroyed
and made again at new sizes between frames) with conventional descriptors, with bindless, with bindless and a set
capped at 8 indices, and with bindless and the render thread, and requires the same pixels byte for byte, no batch
ended for texture slots, retired indices, and no validation error. On the RTX 4070 (Windows) the Khronos validation
layer is not installed, so that run proves pixels, statistics and lifetime but not validation; under WSL Ubuntu 24.04
with lavapipe the same suite runs with the validation layer active ("validation on, 0 errors, 0 warnings").

### Investigated and deferred

- **Vulkan transfer queue.** Uploads are about 1 MB per frame and are recorded into the frame's own command buffer; a
  dedicated queue would add queue-family ownership transfers and semaphores for no measured overlap. Not used.
- **VK_KHR_present_id / present_wait.** `vkWaitForPresentKHR` uses the swap chain, which the render thread presents to
  while the guest thread acquires from it; using it would need the swap-chain lock Lot 2 avoided. The fence-based Low
  latency wait stays. Two queued frames with three Vulkan frame slots was not changed.
- **HD video on the render thread.** Unchanged: videos still take the immediate context.

### Metric comparability with logs 446-448

Unchanged and comparable: the `[perf]` timing line (FPS, frame time, percentiles, lows, CPU = guest thread, present
wait, GPU), the work line, the render thread line's times and counts, and every `perf-detail` line of a run without the
render thread. Not directly comparable: the render thread line's "upload data recorded" (Lot 2's "snapshot", counted
differently), its packets-pending wording (same values), and, in threaded runs, the `gameplay-stable frame breakdown`
(Present is no longer subtracted from guest time). New: the resources line, the Vulkan pipeline and bindless exit lines
and the `[d3d11]` shader lines. GPU copies by purpose add up to the existing "GPU copies" total.

### Metrics added

A fourth `[perf]` line per scope (and in each 5 s window with `--perf-log`) appears when the scope had resource work:

| Field | Meaning |
|---|---|
| texture preparation on the guest thread / on workers | conversion, alpha class, mipmaps and change hash per frame where they ran; conversion and mipmaps split out |
| jobs, used (finished in time, waited, run on the guest thread), stale, refused | texture jobs started; uploads that used one and how; jobs dropped because the texture changed; jobs refused (no slot or budget) |
| guest snapshot and check | what the workers cost the guest thread: the snapshot at submit and the comparison at upload |
| buffers allocated, reused | preparation buffers from malloc against the reuse list |
| GPU copies by kind | presented-picture history, water scene, MSAA resolves, texture moves |
| recorded upload data | geometry, textures, CPU pixels, other (threaded Direct3D 11) |
| shader and pipeline builds | per frame, how many came from a persistent cache, and pipelines created at their first draw inside a frame with their time |

Asynchronous work is reported only when it ran: with the setting Off, or when no worker started, there are no jobs and
all preparation time is on the guest thread.

### Comparing Lot 2 and Lot 3

Build: `.\tools\build.ps1 -Config Release` (the maintainer runs it; it builds `trespasser_recomp` incrementally). Start
each run with `--perf-log`, from the same save, the same route (or standing still), quitting from the menu so the exit
summary is written; three runs per configuration. Fixed settings for every run: Direct3D 11 (and once more with Vulkan),
the same Graphics card, Render resolution 1440p, MSAA Off, Ambient occlusion Off, Texture filtering Nearest, Water
refraction On, Enhanced sky On, Threaded rendering On, Frame queue 2, Low latency mode Off, Frame rate limit Unlimited,
the same cheats.

1. **A, VSync On:** Async resource preparation Off, then On. Shader cache On. Bindless textures Off.
2. **B, VSync Off:** the same two.
3. **C, cold and warm shader cache:** Shader cache On; delete `user_data\cache\d3d11_shaders.cache` and
   `user_data\cache\vulkan_pipeline.cache*` before the first run (cold), keep them for the next two (warm). Compare the
   `[d3d11] 20 shaders ...` and `[vulkan] pipeline cache ...` lines, the time between `[launch] phase=renderer` and the
   first hardware frame, and the exit line `created at their first draw inside a frame`.
4. **D, threaded rendering Off and On** with Async resource preparation On.
5. **E, Vulkan only:** Renderer Vulkan, Bindless textures Off, then On; compare `batch_flushes_texture_full` and the exit
   line `bindless textures: on; N draws through the bindless set`.

Compare the `[perf] gameplay` timing line (FPS, average, p95, p99, 1% and 0.1% lows, CPU), the resources line (texture
preparation on the guest thread against on the workers, jobs used, waited and stale), `texture arrays: N pages` and
`batches ended by ... 16 texture arrays full`, and `address space ... (peak ...)`. A difference smaller than the spread
between the runs of one configuration is not a result; no gain is claimed before such runs exist.

## Lot 4: Vulkan performance, resource waste and the geometry pipeline

### Reference runs (logs 449 and 451)

Release, clang-cl x86, RTX 4070, English 1.0.116, Beach, 2560x1440 internal, VSync On, Nearest, MSAA 1x, AO Off, water
refraction and enhanced sky On, Threaded rendering On (Frame queue 2), Async resource preparation On, Shader cache On.
Observational runs with a moving player, not controlled benchmarks; the routes differ. Copies in
`build\perf-reference\lot3_d3d11_trespasser_recomp_449.log` and `lot3_vulkan_trespasser_recomp_451.log`.

| `[perf] gameplay` | 449 (Direct3D 11) | 451 (Vulkan 1.4.357, bindless 4096) |
|---|---|---|
| Frames / seconds | 5983 / 102.0 | 3903 / 91.0 |
| FPS / average | 58.6 / 17.05 ms | 42.9 / 23.33 ms |
| p99 / 1% low / 0.1% low | 31.64 ms / 29.6 / 22.2 FPS | 50.87 ms / 15.2 / 6.3 FPS |
| CPU (guest thread) | 13.70 ms | 23.33 ms (includes swap-chain waits, below) |
| Present wait | 15.42 ms (render thread) | 0.11 ms (render thread) |
| GPU | elapsed 14.26 ms | execution 6.26 ms |
| Texture uploads | 6.84 (1.029 MB), 0.13 ms | 11.84 (2.012 MB), 1.93 ms |
| CPU polygons (section) | 3.00 ms | 4.59 ms |
| Texture jobs / used | 23.02 / 1.74 | 34.69 / 1.47 |
| Workers / guest snapshot | 4.140 ms / 0.303 ms | 6.666 ms / 0.381 ms |
| Render thread busy | 15.45 ms | 0.17 ms |

Log 451 also reports 17,268,666 legacy draws through the bindless set, no descriptor-capacity fallback, no texture-full
batch flush, no failed D3D call and a normal exit.

### Why Vulkan was slower

1. **The Vulkan renderer was compiled without optimisation.** `CMakeLists.txt` strips `/O*` from
   `CMAKE_C_FLAGS_<CONFIG>` for the whole top directory so the lifted sources take `TRESPASSER_GEN_OPT` alone, and gives
   the options back per host source. The C libraries of the same directory got nothing, and a C source without `/O`
   compiles at `/Od`: `jpt_vulkan` (all of `src/vulkan`, 7 files), `jpt_common` (40 files: render queue, worker pool,
   hashes, blob cache), `jpt_lzma` and `jpt_miniz`, in Release and RelWithDebInfo alike. `vk_win_renderer.c` is a host
   source and was optimised; everything it calls in `vk_renderer.c` was not. Evidence from log 451 and the Release
   binary: the hottest port block (+0x49953E0, 1.9%) disassembles to the RGB565 texel conversion loop with every
   value kept on the stack; port code takes 26.9% of the guest thread against 12.5% in 449, `vcruntime140.dll` 8.4%
   against 2.3% (calls a `/Od` build never inlines); a hardware polygon costs 1.15 us in `DrawPolygon` against 0.80 us
   (session totals: 14,280,223 polygons in 16,491 ms against 19,539,601 in 15,701 ms), and uploads 1.93 ms against 0.13.
   The four libraries now take the configuration's options (`/O2 /Ob1`), and `test_compile_commands.py` fails when a
   library linked into the game compiles without optimisation. The Linux build uses CMake's own `-O2` and was not
   affected. Direct3D 11's own sources were optimised, but the shared worker pool and render queue it uses were `/Od`
   too.
2. **Swap-chain waits were counted as CPU.** With the render thread, the guest thread itself waits for the frame slot's
   fence, for the render thread's Present and in `vkAcquireNextImageKHR`; with FIFO that is where VSync blocks. Log
   451's "CPU 23.33 ms" includes it. These waits (`cpu_acquire_ms`) are now taken out of CPU time on both hosts and
   shown as `swap-chain and frame-slot wait` at the end of the timing line (only when non-zero, so Direct3D 11 lines
   keep their shape). Log 451's CPU value is therefore not comparable with later Vulkan logs.
3. **Counters that read zero but were not measured.** Vulkan never counted texture cache hits (0.0%: misses only),
   counted the presented-picture copy without its bytes, and never counted the water scene copy or MSAA resolves. All
   three are now measured on both hosts with Direct3D 11's definitions; texture recreations (resize, dynamic demotion)
   count as misses on Vulkan. "Recorded upload data" exists only for threaded Direct3D 11 command lists and now reads
   `n/a` elsewhere instead of 0.000 MB.
4. **Not measured in log 451:** the 39.1 scene passes per frame (164,991 over 4,223 hardware frames). Every texture or
   polygon upload inside a frame ends the render pass; the split by reason was logged only in the `JPT_VULKAN_STATS=1`
   windows, which log 451 does not contain. The Windows Vulkan exit summary now always has a `scene passes ended by`
   line. Moving uploads ahead of the pass would reorder them against earlier draws that sample the old texels, so it is
   not done without that split.

No FPS change is claimed for any of these before new logs.

### Resource preparation waste

Every Unlock, Blt or Load of a non-dynamic mipmapped texture started a whole preparation (snapshot, conversion,
mipmaps, hash). A result was dropped without being counted when the game wrote the texture again before its upload,
when its slot was taken for a newer job, when the texture was released or became dynamic, and at device or level
resets; only "used", "stale" and "refused" were reported, which left 33 of 34.69 jobs per frame unexplained in 451
(21 of 23 in 449).

- **Lifecycle accounting.** Each job now ends exactly once: used, stale, cancelled before start, or discarded after
  preparation (written again before the upload, evicted, released or reset); "completed" counts jobs whose work ran.
  `resource_tests` checks that submitted equals the sum of those ends.
- **Admission by observed behaviour** (`texture_prep.c`, a 1,024-entry advisory table per texture). A texture written k
  times between its last two uploads is prepared from its k-th write on; a texture whose results were evicted before
  any upload asked for them skips 1, 3, 7 ... 63 writes, and an upload that finds nothing prepared admits its next
  write again. Writes left to the upload are counted as "not admitted". A wrong prediction only moves work back to the
  synchronous path the renderer always had; the 24 MB budget, the 32 slots and the byte-for-byte check at upload are
  unchanged.
- Dedup across different surfaces with equal contents was not added: it needs a content hash at submit, the cost the
  workers exist to remove.

### The original geometry pipeline

Analysed in the English 1.0.116 image (`guest.img`); every function below has a counterpart in Spanish 1.1.117 that
differs only in relocated addresses (Russian 1.0.116 shares the English lift; Brazilian Portuguese the Spanish one).
Shares are of guest-thread samples in log 451.

| Function (es-117) | Share | Role | Class |
|---|---|---|---|
| `sub_00526100` (0x50C100) | 3.1% | global depth sort: binary tree of polygons, splits a polygon by another's plane | polygon sorting |
| `sub_0051B550` (0x5014E0) | 1.9% | per-mesh render body (`CMesh::Render` slot 0x6C via 0x5194F0): object-space backface cull, outcodes, occlusion, CPU lighting, clipping through the camera, `CRenderPolygon` building, depth buckets | polygon building |
| `sub_0053A4A0` (0x5203F0) | 1.3% | screen rectangle and depth range of a render polygon | sorting support |
| `sub_0055B560` (0x541620) | 1.1% | D3D submission: lazy state, D3DTLVERTEX build with fog, one `DrawPrimitive(TRIANGLEFAN)` per polygon (the only call site) | submission |
| `sub_004CDF40` (0x4B3AB0) | 1.0% | presence (quaternion, scale, position) times transform | transform math |
| `sub_00519B20` (0x4FFAB0) | 1.0% | recursive partition traversal: LOD and shape choice, bounding volume against the camera, occlusion, impostor cache, then the shape's render slot | traversal, visibility |
| `sub_00539190` (0x51F0E0) | 1.0% | per-vertex or per-polygon lighting over three light lists | lighting |
| `sub_0048F760` (0x46E010) | 0.9% | object-space points to camera space with outcodes (mesh points at mesh+0x34, stride 12) | vertex transform |
| `sub_00633720` (0x634900) | 0.9% | perspective outcode of one point (vtable 0x651DDC slot 0x78) | clipping |
| `sub_004A7B10` (0x48A8E0) | 0.7% | plane against oriented box | visibility |
| `sub_0049CE90` (0x47B9A0) | 0.7% | terrain quadtree traversal and triangle backface test | terrain |
| `sub_004CE3C0` (0x4B3F30) | 0.6% | presence times point (47 call sites: physics, AI, renderer) | transform math |

The earliest point where object-space vertices, polygon indices and the object-to-camera transform are together is
the entry of `sub_0051B550`: the mesh (`[ebp+8]`: points +0x34/+0x30, polygons +0x1C/+0x18 stride 0x28) and the 0x30-byte
transform (`[ebp+0x18]`, built by `sub_004CDF40` in `sub_00519B20`).

### GPU geometry, static geometry cache and instancing: not implemented

What reaches the legacy Direct3D interface carries no geometry to cache or instance: about 4,400 `DrawPrimitive` calls
a frame, each one polygon as a pre-transformed, pre-lit, pre-fogged D3DTLVERTEX triangle fan (format 0x1C4). Capturing
at `sub_0051B550` instead is blocked by what the engine does on the CPU between that point and the draw:

- Lighting per vertex or per polygon through virtual light classes, folded into colour ramps; bump-mapped polygons
  light in tangent space for the software bump maps.
- Culling per polygon (backface, outcodes, occlusion) and clipping through a camera virtual call, so the polygon set
  differs every frame.
- A global depth sort across all objects that splits polygons by each other's planes (`sub_00526100`): draw order
  depends on other objects, and translucent polygons need that order.
- LOD, shape and impostor decisions in `sub_00519B20`; impostors and terrain textures rendered into memory rasters.
- Fog computed per vertex at submission.

Moving transformation to a vertex shader would need the lit colours, the clip results and the sorted order the CPU
still has to produce, so no CPU work would be removed; a static mesh would have to bypass the sort, which changes
draw order. No setting is exposed for GPU geometry, the static geometry cache or instancing. The upstream
implementations agree: RT64 transforms on the GPU because the N64 display list carries model-space vertices and
matrices; UnleashedRecomp caches guest vertex buffers because the Xbox 360 game owns them and only mirrors the
guest's own instancing; neither merges ordinary draws.

### Native and SIMD functions: candidates, not installed

The lifted code evaluates each x87 expression in double precision in the original operand order and rounds at every
store (for `sub_0048F760`: `(m3*y + x*m0) + m6*z + t`, then `(float)`), so an SSE2 double-precision kernel with the
same order is bit-exact; a single-precision one is not, and outcodes and sort keys test sign bits and float ordering.
Candidates by cost and certainty: `sub_0048F760` with `sub_00633720` inlined when the clip object's vtable is 0x651DDC
(1.8%), `sub_0053A4A0` (1.3%), `sub_004CDF40`, `sub_004CE3C0`, `sub_004A7B10` (2.3% together). Together they bound the
saving at a few tenths of a millisecond per frame. They are not installed in this lot: a new override needs a stable
entry, and `tools/run_lift.py` renames the lifted body only when the lifts are generated, so each one means new lift
artifacts for all three lifts. No CPU feature detection or setting was added for code that does not exist.

### CPU polygons

The `memory_raster` fallbacks of log 451 (5,220 perspective-textured, 3,341 bump, about 0.1 per frame) are polygons
drawn into non-screen rasters (impostors, textures): their output is guest-visible memory and stays on the CPU. The
4.59 ms "CPU polygons" section is mostly the per-polygon `DrawPolygon` cost of the hardware path (above), not software
rasterisation: the two largest screen families took about 0.35 ms per frame (`sub_0057B7B0` 309,616 polygons in
1,190 ms and `sub_005D3340` 39,273 in 328 ms over the 4,318-frame session).

### Temporal rendering

No interface was added: the renderer has no captured object or camera transform to put behind one. The hook points
are known (`sub_00519B20` builds each instance's object-to-camera transform at 0x519EAD; `sub_0051B550` receives it
with the mesh), and the D3DTLVERTEX stream keeps no identity, so motion vectors would need those hooks first.

### Comparing Lot 3 and Lot 4

Build `.\tools\build.ps1 -Config Release` (rebuilds `jpt_vulkan`, `jpt_common`, `jpt_lzma`, `jpt_miniz` optimised).
Every run: `--perf-log`, the same save, the same route (or standing still for 60 s), the same Graphics page (1440p,
MSAA Off, AO Off, Nearest, water refraction and enhanced sky On, Threaded rendering On, Frame queue 2, Low latency Off),
**VSync Off and Frame rate limit Unlimited**, quit from the menu; three runs per configuration.

1. Direct3D 11 and Vulkan separately, Async resource preparation Off and On.
2. Vulkan only: Bindless textures Off and On.
3. Compare the `[perf] gameplay` timing line (FPS, average, p99, lows, CPU, and on Vulkan the swap-chain wait), the
   resources line (jobs, used, discarded by reason, not admitted, workers and guest snapshot time), the profile lines
   (port code share, `vcruntime140.dll`), the `DrawPolygon` per-polygon cost, and on Vulkan the `scene passes ended by`
   exit line.

A difference smaller than the spread between runs of one configuration is not a result.

## Lot 4B: fewer settings, async texture preparation removed, World Detail

### Logs 454, 455 and 456

Vulkan, RTX 4070, 2560x1440, VSync Off, Bindless and Threaded rendering On; copies in `build\perf-reference\lot4_*`.
Observational runs with different routes: the difference between them is not an isolated measurement.

| `[perf] gameplay` | 454 (VSync On, async On) | 455 (async On) | 456 (async Off) |
|---|---|---|---|
| FPS / average | 46.1 / 21.70 ms | 52.4 / 19.07 ms | 56.7 / 17.62 ms |
| 1% low | 17.0 FPS | 23.9 FPS | 25.0 FPS |
| CPU (guest thread) | 20.33 ms | 19.01 ms | 17.57 ms |
| texture preparation | 6.825 ms on workers | 4.773 ms on workers, 0.291 ms snapshots | 0.143 ms on the game thread |
| jobs / used / discarded / cancelled | 34.20 / 1.45 / 28.65 / 4.09 | 21.19 / 1.35 / 17.34 / 2.50 | none |

17.30 of 455's 17.34 discarded jobs were "written again before the upload", and the admission prediction refused
0.08 writes a frame: the textures the game rewrites are rewritten before nearly every upload, so preparing ahead cannot
be made useful. 456 also reports no failed D3D call, no bindless fallback and a normal exit.

### Removed

Speculative texture preparation: `src/host/texture_prep.c` (jobs, snapshots, the admission table, cancellation and
eviction, preparation buffers), its calls in the Direct3D 11, Windows Vulkan and Linux Vulkan texture paths, the
`async_resources` setting, `--async-resources`, the resources line's job fields and their tests. Every texture is
converted, its alpha classified and its mipmaps built at upload on the game thread, by the same functions as before
(`ao_fog_tests` draws rewritten mipmapped textures with the worker pool running and requires the same pixels and no
texture job). The worker pool stays for parallel shader compilation and Vulkan pipeline prewarming.

### Performance optimizations

These replace the Threaded rendering, Frame queue, Low latency mode, Async resource preparation, Shader cache and
Bindless textures settings. They are always on; `--performance-optimizations off` is for comparisons. `src/common/jpt_perf_policy.c` decides for both hosts:

| Part | Off | On | Why |
|---|---|---|---|
| Render thread | off | on; Direct3D 11 only with the driver's own command lists | runtime-emulated deferred contexts replay serially on the immediate context: extra recording for nothing |
| Frame queue | 1 | 1 | no measurement showed 2 better; 2 adds a frame of delay |
| Low latency | off | off | its wait lowers the frame rate; `--low-latency on` for comparisons |
| Shader and pipeline caches | off | on | cold starts compile 20 shaders and create pipelines inside frames |
| Workers (shader compilation, pipeline prewarm) | none | 1-3 threads | only start-up work; no per-frame jobs |
| Vulkan bindless | off | on when the device supports it | removes batch breaks for the 17th texture array; same pixels; conventional descriptors otherwise |

The detailed command-line options remain for controlled comparisons and are logged as such.

### Direct3D 11 by default

Windows defaults to Direct3D 11 (new files, missing or invalid values, Reset); the launcher no longer offers Auto on
Windows, and the version 4 migration turns `renderer = auto` into `d3d11`. Vulkan and Software stay; an explicit
choice is kept. Linux keeps Auto (Vulkan).

### World Detail

Values from the engine's own measures (1440 lines, about 1251 px per metre at 1 m; the LOD metric 0x00476F40 is
(radius x scale)^2 over the squared distance, so a factor of 4 doubles each LOD distance):

| | Standard | High | Maximum |
|---|---|---|---|
| object draw distance (times the level's culling) | 1.2x | 2.0x | 3.0x |
| a 1 m object drawn to | 150 m (about 17 px) | 250 m (about 10 px) | 375 m (about 7 px) |
| 3D until the bounding sphere spans | 256 px | 128 px | 48 px |
| a 4 m tree stays 3D to | 39 m | 78 m | 208 m |
| 3D distance clamp | 25-150 m | 50-300 m | 133-800 m |
| entities at rest | 15 m (1998) | as static objects | as static objects |
| mesh LOD | the game's | always the most detailed | always the most detailed |
| terrain mesh error at 480 lines (near / far) | 4 / 12 | 3 / 9 | 2 / 6 |
| terrain own textures to | 750 m | 1000 m | 1000 m |
| distance hysteresis once drawn | none | 10% | 10% |
| scene heaps (polygons) | 80000 | 120000 | 160000 |
| terrain heaps | 4x | 6x | 8x |

The Standard column holds where the processor prepares the game's meshes (a Vulkan card without clip distances). With
Direct3D 11 and Vulkan the graphics card draws them, and an object kept 3D there no longer costs its impostor. Standard then takes High's 3D distances, model
level, rule for entities at rest and hysteresis, with objects drawn 1.5x as far; terrain and heaps keep the column's
values. Logs 728 (High) and 731 (Standard, before this change) followed different routes, so their difference is not an
isolated measurement: renders into the image cache and other passes 12.2 and 125.7 a frame in InGen Town, texture
uploads of a frame in the budget 0.4 and 16.5. High's scenes held at most 14773 polygons in those logs, so the column's
80000 are enough. The new Standard has no measurement yet.

Every distance stays within the level's far clip, which is never changed, and static meshes under 1.5 px are still not
drawn. A scene at 85% of its polygon or vertex capacity lowers Maximum to High for the rest of that level (logged);
the heaps' commits stay inside their reservations as before. Address space: Maximum reserves about 34 MB more than
Standard (log 449's peak was 1511 MB of 2048 MB). The 64-bit host (Windows x64 and Linux) builds the same
`engine_limits.c` and applies it with a hardware renderer; this is not yet validated in play there.

Not done, and why: mesh LOD counters need an override of the LOD choice 0x004A7F10 (new lift artifacts), so the log
says LOD levels are not visible to the host; keeping an impostor's texture while its object is 3D needs the render
cache to survive `bShouldCache`'s `DeleteRenderCache` (also new overrides); dithered LOD blending needs per-object
alpha the D3DTLVERTEX stream does not carry; group impostors follow the same pixel rule as their members.

### Telemetry

- The slow-frame CPU polygon line counted only Direct3D 11 frames (every Vulkan log said `0 of 0`): it now counts the
  `[perf] gameplay` scope's frames for every renderer.
- New `[graphics] World Detail` exit line: meshes drawn and objects drawn as impostors per frame, the farthest mesh
  drawn, the farthest object kept 3D, the scene arrays' peak against their capacity, and a capacity fallback.

### Comparing (maintainer runs)

Build: `.\tools\build.ps1 -Config Release`. Same save, level, camera positions and route; `--perf-log`; quit from the
menu; three runs per configuration.

1. Direct3D 11, VSync Off, Frame rate limit Unlimited, World detail Standard: `--performance-optimizations off`, then without it.
2. Direct3D 11, the faster of 1: World detail Standard, High, Maximum, with screenshots (the system's screen capture, for example Win+Shift+S)
   from the same spots: a tree line at 50-150 m, rocks and buildings at 100-300 m, terrain towards the horizon.
3. Vulkan: the same as 1 and 2 once.

Compare the `[perf] gameplay` line, the `World Detail` exit line, `image cache` and `pop-in sources`, `address space
... (peak ...)` and the `[terrain]` lines. No gain is claimed before these runs.

## 64-bit host: native span walkers and render bounds

Isolated in `water_tests` on Windows AMD64. Each figure is one call over 40 rows and 6400 pixels, lifted body against
host code. All results match byte for byte.

| Routine | Lifted | Host | Speed-up |
|---|---|---|---|
| `0x0063DC60` plain spans | 17.8-20.4 us | 9.5-9.7 us | about 2.0x |
| `0x0063DA50` colour-keyed spans | 21.8-23.5 us | 11.2-12.3 us | about 1.9x |
| `0x0063F360` lit, keyed spans | 28.6-31.6 us | 13.7-15.3 us | about 2.1x |
| `0x0063F5E0` lit spans | 25.3-26.9 us | 15.2-16.4 us | about 1.7x |
| `0x00640FE0` bump spans | 27-29.7 us | 19-19.7 us | about 1.45x |
| `0x0053A4A0` render bounds (10 vertices, installed since phase 4 completion) | 38.2 ns | 34.0 ns | 1.1-1.3x |

The walkers gain where the lifted code pays for lazy flags in tight loops, immediates read back from the patched code,
and a backedge count every row. Straight-line geometry such as the render bounds is already close to native once the
x87 values live in locals and the guest base is a constant. The heavy-window estimate is 0.5-0.7 ms, from the
profiler's self time for `0x0063DA50`, `0x0063F360` and `0x0063DC60`. It has not been measured in play.

## 64-bit host: frame-time variance, disk reads under the machine lock

Logs 593-596 supersede the earlier gameplay baseline (avg 26.55 ms). Gameplay averages about 12 ms; the open problem is
variance: about 31% of frames exceed 16.67 ms, p95 is about 22 ms, and the p99.9 and 0.1% lows come from isolated spikes.
Loading, menus, videos and gameplay are reported separately, and overlapping CPU and GPU times are never added.

**Spike cause.** Frames above 33 ms showed 34-99 ms of machine wait, with the profile pointing at one holder
(`0x005FB070`). The guest ran `ReadFile` and `WriteFile` on the plain-fd path while holding the machine lock, so a
cold read stalled every thread that needed the machine. `file_io_released()` in `linux_hle.c` now releases the machine
around transfers of 16 KiB or more (lowered to 1 KiB in the next section). Covered by
`test_large_file_io_releases_the_machine` in `linux_hle_tests.c`. The runtime effect is not measured.

**Diagnostics (default on).**

- `gameplay frame budget` line: for frames over and within 16.67 ms, which timers and counters grow in the over-budget frames.
  It is printed only when over-budget frames exist (`fm_format_budget`, `frame_metrics_tests`).
- The guest profiler lists 32 hot host functions instead of 16.

**Compiler A/B (isolated, `build/cmake/ab-opt-x64`, `water_tests --quick`, one job).** Lifted bodies built with
`/clang:-O1`, `-O2` (current default) and `-O3`, two passes in opposite order. Best of two, lifted time per call:

| Routine | O1 | O2 | O3 |
|---|---|---|---|
| plain spans | 23.9 us | 34.3 us | 26.7 us |
| colour-keyed spans | 31.0 us | 27.1 us | 27.7 us |
| lit, keyed spans | 41.4 us | 64.7 us | 43.9 us |
| lit spans | 30.3 us | 52.6 us | 34.9 us |
| bump spans | 39.2 us | 33.8 us | 38.7 us |
| polygon submission | 2.28 us | 2.24 us | 2.33 us |
| render bounds | 79.7 ns | 68.9 ns | 85.2 ns |

The machine was shared and loaded: the host reference column, which is the same code in every build, moved by 40% between
runs, and the O2 figures are 1.5-2x above the quiet-machine figures in the table above. No level wins consistently, and
the spread inside one configuration is larger than the spread between configurations. The default stays `-O2`. ThinLTO is
not applicable to the lifted files, which are compiled one translation unit at a time with `/Ob1`. PGO needs an
instrumented run of the game and is left to a maintainer session.

**Not changed, no evidence yet:** `DrawPrimitive` state caching, `TextOutA` text-layer cost, native replacement of more
lifted functions, the backedge yield hook, O3 or ThinLTO for lifted code.

**Next run.** Compare `[perf] gameplay` percentiles and the `gameplay frame budget` line against logs 593-596. If the machine wait
of frames above 33 ms is still large, the next step is the backedge yield hook on `0x005FB070`. Stable 60 FPS is not
claimed.

## 64-bit host: machine lock behind small reads, and where the frame time goes

Log 597, gameplay: 6241 frames, 12.36 ms average, p95 23.3, p99 27.5, 30.7% of the frames over 16.67 ms. The frames inside
the budget average 8.5 ms and the frames over it 21.0 ms, with 3172 against 5468 draw calls and 10257 against 18599
imports per frame: the slow frames are the busy scenes, not a separate stall. Lifted code (7.8 ms) and imports (4.4 ms)
are the cost; the GPU averages 3.6 ms and the render thread is idle 99% of the time.

**Residual machine wait.** The slowest frame (56.74 ms) had 44.10 ms of machine wait and one 11 KB read. The read was not
released: the plain-fd path released from 16 KiB, and the `Stream.tpa`, `Effects.tpa` and `Ambient.tpa` reads (the audio
chunks, 11-12 KB each) go through `stream_vfile_read`, which never released the machine at all. A cold page behind either
read held every other guest thread, and the presenting thread when it came back for the machine.

- `FILE_IO_RELEASE_BYTES` is now 1 KiB: the read or write releases the machine around the system call. Under 1 KiB the
  data comes from the page cache and a release costs more than it saves.
- `vfile_read_released` releases around `stream_vfile_read` for disk-backed views. Memory views
  (`stream_vfile_is_memory`) keep the machine. The read touches only the handle's own position and read-only pack
  tables, so it is safe without the machine; the handle table entry is not used after the release.
- The profile showed `sub_005FB070` holding the machine only 0.0%; the backedge yield hook stays uninstalled until a
  log shows a hold that the I/O change does not explain.

**Diagnostic.** A wait of 8 ms or more on the presenting thread logs one `[spine]` line (24 per run) with the holder's
TIB, how long it kept the machine, the import it was in (or lifted code) and the last lifted function. It reads the
clock only where the machine is released or taken, never per import.

**`memory_raster`.** `tgpu_polygon_lock` runs at a polygon's first screen Lock. A perspective or bump polygon that ends
while still pending never locked the screen: its rasteriser writes into a memory surface (an impostor, a work buffer),
which the guest reads back later. 5294 of 5305 perspective polygons are of this kind. A GPU path for them needs a render
target per memory surface and a synchronised read-back at the guest's next access, with the original blend, depth and
draw order; it is not a change that can be made without building and measuring, and no fallback was removed.

**`DrawPrimitive`.** 24.3 million draws were 24.3 million straight from guest vertices (no conversion copy), 303 batches
for 3876 calls per frame. The import costs 0.63 us per call, of which the arguments, the page-table check and the texture
lookup are small beside `draw_translate`'s per-vertex copy. The backend's sampled stage timers (`draw_ms`) already split
it; no stage is large enough in the profile (`draw_translate` 0.11, `seam_set` 0.11, `texture_for` 0.07,
`viewport_box` 0.06 ms per frame) to justify an unmeasured rewrite.

**Not done in this round, and why.** No build was authorised, so nothing native was added: the geometry functions
(`sub_00526100` with 4.05 ms inclusive, `sub_00519B20`, `sub_0051B550`) and the rasteriser ones need a native
replacement with a Unicorn differential test, which needs a compiled kernel. `_ftol` (`sub_00626B92`, 0.18 ms self) was
listed but never installed (see the next section). Separating OS preemption from lifted time needs a per-frame
thread CPU clock: Windows `GetThreadTimes` ticks at about 15 ms, so it needs the cycle counter calibrated against the
time stamp counter, and that was left for a build that can be measured.

**Next run.** Compare the `[spine] machine wait` lines (none expected above 8 ms from reads), the slow-frame list and the
pacing line with log 597. Targets (p95 and p99 under 16.67 ms) are not claimed.

## 64-bit host: `_ftol`, draw state, span walker checks and processor time

Log 598 attributed host time per frame from the matching binary's symbols: import dispatch (`import_trampoline` 0.18 ms,
the time split 0.15 ms, thunk calls 0.09 ms), page-table pointer checks 0.11 ms, `seam_set` 0.16 ms, `draw_translate`
0.18 ms, span rows 0.30 ms and the span walk with its alias checks 0.28 ms. The `_ftol` import thunk ran lifted
(0.23 ms self).

- **`_ftol`.** The features are installed before the imports are bound, so the thunk check found the slot still
  holding the RVA of the import's hint and name and refused the override. The check now also accepts that unbound form,
  naming `_ftol` by name and never by ordinal. Expected saving about 0.2 ms per frame; not measured in a game run.
- **Draw state.** Every draw on the D3D11 seam compared 23 render and stage states one call at a time. Only
  `seam_apply_state` writes those states, so a draw whose 23 values match the last applied ones now skips them with one
  comparison. The device ends in the same state and the same batch breaks happen. The Vulkan renderer builds a pipeline
  key per draw instead and is unchanged.
- **Span walkers.** Each call rebuilt its table of about 30 globals kept in registers and tested five ranges against
  every entry. The table is now built once per kind (again when the kernels are installed or rebound), sorted, and
  searched. The answers are the same: water_tests compares the lookup with the full scan on 44100 ranges.
- **Processor time.** The presenting thread's own CPU time per frame: `CLOCK_THREAD_CPUTIME_ID` on POSIX, and
  `QueryThreadCycleTime` on Windows, whose cycle rate is measured once against the clock over the existing 2 ms
  calibration rather than assumed. The guest line adds "on a processor X ms; lifted code and imports Y ms, so at least
  Z ms of them preempted or paging", and each slow frame shows its own value. A preemption during calibration would
  overstate the Windows figure.

Not done: native geometry (`sub_0053A680` is about 200 x87 instructions with branches, a callee and several exits, and
the others are larger), `memory_raster` on the GPU, and the Flip spike of log 598 (slow frame #1, 175 ms, 154 ms of it
in the Flip renderer stage and not attributed below it). Each needs a differential test or a runtime measurement first. The per-import clock reads
stay exact; sampling them would change what the guest line reports.

## 64-bit host: plain guest memory in lifted code, specialized span walkers

Log 599: 60.2 FPS average, P95 28.96 ms, 52% of frames over 16.67 ms. In gameplay the lifted code takes 10.7 ms per
frame and imports 5.6 ms. The most self time goes to geometry: `sub_00526100` 0.63 ms, `sub_0051B550` 0.61 ms,
`sub_00519B20` 0.37 ms, `sub_0053A680` 0.24 ms and `sub_00539190` 0.20 ms per frame. `_ftol` is installed (71 of 85
overrides). The checks added in the previous round run once per frame (thread processor time), once at startup (its
calibration) or once per draw (one comparison of the draw state). None of them showed up as a regression.

- **Plain guest memory.** pcrecomp reads and writes guest memory through volatile pointers. As a result, no lifted load
  or store could be forwarded, merged or dropped, not even a register spilled to the guest stack and read back on the
  next line. Patch `0005` adds `RECOMP_MEM_PLAIN` to pcrecomp, and the lifted objects are built with it (CMake
  `JPT_LIFTED_PLAIN_MEMORY`, ON by default). They were already built without type-based aliasing. Host code keeps its
  volatile accesses. water_tests compares the lifted walkers with their native kernels and with an O0 copy that keeps
  volatile accesses: 5100 of 5100 identical. Same machine, both builds run in turn, lifted span walkers per 40-row
  call (µs):

  | Kind | Volatile | Plain |
  |---|---|---|
  | plain | 21.4 / 26.4 | 19.6 / 18.0 |
  | lit keyed | 34.8 / 38.4 | 26.1 / 30.2 |
  | lit | 29.4 / 30.2 | 21.7 / 24.6 |
  | bump | 37.9 / 31.8 | 24.9 / 21.6 |

  The small functions in the same test (polygon submission, render bounds, occlusion) differ by no more than the run
  noise. The effect on the geometry functions above has not been measured in a game run.
- **Span walkers per row width.** water_tests now also times rows of 8, 16, 24, 32, 48, 64, 96 and 160 pixels, to
  match the game, where most rows are a few dozen pixels wide. The row loop is inlined into each kind's entry point,
  so it no longer chooses the kind for each row. Native, ns per row: plain 28 → 21 at 8 px, 96 → 75 at 48 px,
  306 → 240 at 160 px; lit keyed 38 → 29 at 8 px; bump 43 → 38 at 8 px. Lit at 32 px got slower in one run
  (153 → 228 ns); a second run was too noisy to confirm or rule this out. Computing each texel index in closed form
  instead of the carry chain gave the same pixels but was slower (485 against 306 ns per 160-px row), so it was
  removed.

Comparing on the same route: build once with the defaults and once in another build folder with
`-DJPT_LIFTED_PLAIN_MEMORY=OFF`. `JPT_SPAN_KERNELS=0` runs the lifted span walkers.

Not done, and why:

- **Native geometry.** No native replacement for any of the five functions. Overrides replace whole functions.
  `sub_00526100` (4701 lifted lines), `sub_0051B550` and `sub_00519B20` mix x87 arithmetic with calls back into
  lifted code. `sub_00539190` lights each vertex through virtual calls. `sub_0053A680` has about 200 x87
  instructions, branches and several exits. Replacing only their loops would need pcrecomp to call out from inside a
  function, which it cannot do today.
- **Parallel geometry.** Lifted code is not safe to run on several threads at once, and no native geometry kernel
  exists yet to give to the workers.
- **The rest of the list.** The rasterizer's `memory_raster` fallbacks still run on the CPU, and DrawPrimitive gains
  nothing beyond the draw-state check of the previous round. The Present stall of log 598 is unexplained.
  LTO and PGO were not tried; O2 stays the baseline.

## 64-bit host: regions inside lifted functions, windowed Present, plain-memory wait loops

Log 600: 55.0 FPS average, P95 23.5 ms, 70.6% of frames over 16.67 ms; the guest thread averaged 16.67 ms in the last
window with 1.5 ms of queue-slot wait, the render thread 6.35 ms busy and 11.8 ms idle, and no pacing wait.

- **Regions.** Lift hooks (`src/host/lift_hook_list.h`) already ran host code before an instruction inside a lifted body.
  A region (`src/host/lift_region_list.h`) adds the missing half: the host function may take over a straight stretch
  and the body continues at the stretch's end. `tools/lift_hooks.py` accepts a region only when the stretch is one run of
  instructions without a call, return, indirect jump or jump out, its bytes match the listed FNV-1a, and its end is an
  instruction of the same body (which gets a label). The host function returns 0 to leave the lifted instructions to run, so every fallback keeps the original code.
  `tests/test_lift_hooks.py` covers the checks on fixtures; `water_tests` runs a stretch extracted from the generated
  function (`tools/extract_region.cmake`) against the host function over random states, aliasing cases and the yield
  boundary, comparing registers, flags, the x87 stack, memory, the back edge count and yields.
- **First kernel, not installed.** `lift_region_0053A6C9` (the triangle-fan loop that sums a polygon's area in
  `sub_0053A680`) matches the lifted stretch (water_tests: 6320 of 6320 finite cases identical; NaN inputs differ only in a
  payload, as for the other kernels), but it is no faster for the polygons the game draws: lifted / host ns per call at
  3, 4, 6, 8, 12, 24 vertices 12/18, 16/21, 24/28, 36/37, 61/50, 136/95 (second run). The list is therefore empty and the lift is
  unchanged. The self time of the five geometry functions of the request is 2.2 ms per frame in log 599 (0.63, 0.61, 0.37,
  0.24, 0.20), spread over many loops that call back into lifted code; replacing loops one by one cannot reach the
  several milliseconds that are missing.
- **Present.** The D3D11 swap chain was a windowed flip-model chain without `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING`, and every
  Present passed flags 0. Such a chain lets the compositor release a buffer only at the monitor's refresh, so Present with
  VSync off still waits for it: this fits a guest thread at 16.67 ms and 6.3 ms of Present wait in log 600. The game's VSync
  setting (off in log 600) is separate from the launcher's own (`requested_vsync=1` in the launcher's line). The chain is
  now made tearing-capable when the factory reports support (and again without the flag if creation fails), and a Present
  with sync interval 0 passes `DXGI_PRESENT_ALLOW_TEARING`; with VSync on the interval is 1 and the flags 0 as before. The swap
  chain line of the log says which applies. Not run in a game; the 175.74 ms spike of log 598 is unexplained.
- **Plain guest memory.** `water_tests` runs a lifted-style wait loop on a guest flag another thread sets, with and without
  a yield hook: it ends in both (clang-cl, /O2; the flag is loaded again in the loop, which the disassembly shows). This holds
  because the loop's back edge may call an opaque hook, not because of a language rule: a compiler that proves otherwise
  would hang a wait on a host-written flag, and the test fails then. The stack probe (`_alloca_probe`) loses its load, which
  only touched pages; the guest stack is committed (`guest_memory.c`), so nothing depends on it.
  `-DJPT_LIFTED_PLAIN_MEMORY=OFF` still builds the volatile accesses.

## 64-bit host: back-edge barrier, ThinLTO and PGO switches, slow-frame waits, texture vector paths

- **Texture conversion and mip generation.** `d3dt_convert_row` and the opaque mip downsample already have SSE2 paths with
  the per-texel reference as fallback (`host_tests`, byte for byte). Extending the vector path to binary-alpha levels (and
  counting coverage with `movemask`) was built and measured with `tests/texture_simd_tests.c`: it wins only when every
  texel is opaque (95 to 60 us for a 256x256 level), and loses once about one texel in 16 is transparent (165 to 194 us), so
  it was not kept. `texture_simd_tests` stays as an x64 and Linux differential test of the mip paths (422 checks).
- **Guest memory.** `patches/pcrecomp/0006` adds `RECOMP_MEM_PLAIN_BARRIER`: with plain guest memory every back edge also
  becomes a compiler barrier, so a guest load in a loop is issued again on every iteration. It is off by default
  (`-DJPT_LIFTED_BACKEDGE_BARRIER=ON`). It orders nothing between threads and defines no race, so the wait-loop cases of
  `water_tests` ending is a regression check, not a proof. The cost on the lifted benchmarks is below the run-to-run noise of
  this shared machine (two identical baseline runs differed by up to 37%), so no conclusion on it is drawn. Changing the header
  recompiles every lifted object once.
- **ThinLTO and PGO.** Release already links the host libraries with ThinLTO. `-DJPT_LIFTED_LTO=ON` (Release) adds it to the
  lifted sources, and `-DJPT_PGO=generate|use -DJPT_PGO_PROFILE=<.profdata>` builds the host and the lifted code instrumented
  or with a profile; `tools/pgo.ps1 -Step Commands` prints the steps and `-Step Merge` merges the profiles the maintainer
  collects. Configure and the compile flags were checked (generate mode puts `-fprofile-instr-generate` on the lifted sources
  and links the profile runtime; `use` without a profile stops); neither was built or measured, as the Release link of the
  lifted sources is long and the profile needs a gameplay run. O2 stays the default.
- **Slow frames.** The slow-frame lines of the log (frames over 33.33 ms, the eight slowest) now carry what the guest
  thread waited for inside the interval: `waited: queue .. ms, pacing .. ms, swap chain .. ms`, next to CPU, present and the
  largest timers, so a spike like the 175.74 ms of log 598 shows whether it was a queue slot, the pacer or the swap chain.
- **Swap chain review (static).** Creation: flip-model, `ALLOW_TEARING` only when the factory reports it, `chain_flags` kept
  for `ResizeBuffers` (flags are preserved, which DXGI requires) and for every Present; a failed resize releases the chain and
  recreates it with a backoff; `DXGI_ERROR_DEVICE_REMOVED/RESET` releases the device and recreates it on the next frame; the
  latency waitable object is created again with the chain. `Present` returning `DXGI_STATUS_OCCLUDED` (a success code other
  than `S_OK`) skips the frame accounting and the pacer for that frame: unchanged, not seen in a log.
- **Not changed.** Geometry regions or SIMD kernels, parallel geometry, span SIMD, memory_raster classes, DrawPrimitive
  batching and the geometry cache have no new implementation in this round: the span texel loop is a byte or word palette
  lookup behind an index recurrence (gather-bound, and the closed form of the index was already measured slower), and the
  geometry loops call back into lifted code, so no larger region with a measured gain was found.

## 64-bit host: host code at /Ob2, measured LTO and PGO, span index chain, occluded Present, guest memory model

- **Inlining of host code.** The x64 RelWithDebInfo configuration (the default of `tools/build.ps1`) compiled every non-lifted
  source at `/Ob1`, which expands only `inline` functions; Release uses `/Ob2`. `water_tests` in the RelWithDebInfo folder, host
  kernels before and after `/Ob2`: water step 0.93 to 0.39 ms (lifted 0.87 ms both times), polygon submission 0.73 to
  0.54 us (lifted 2.0 us), 256-texel row 5.3 to 3.9 us (parity with the lifted code instead of slower), occlusion test
  unchanged. The differential results are identical (6320 of 6320 finite cases). `cmake/JptLinux.cmake` now gives host code
  `/Ob2` in RelWithDebInfo; the lifted C stays at `/Ob1` there (`-DJPT_LIFTED_INLINE=/Ob2` for an A/B, Release unchanged at
  `/Ob2`). Runtime effect in the game is not measured. All earlier host-versus-lifted comparisons of the RelWithDebInfo folder
  were made at `/Ob1`.
- **Span index chain.** With a mask of low bits the texel index no longer masks inside its loop-carried chain
  (`(a & m) + d` and `a + d` agree under `m`; other masks keep the old loop). With minimum-of-five timings, host ns per
  40-row call row, old to new: keyed 160 px 328 to 262, 96 px 178 to 157; plain 160 px 230 to 219, 96 px 154 to 142; lit_keyed
  96 px 243 to 230; bump unchanged. Rejected: four pixels per iteration with one 64-bit store (and a read-modify-write for
  keyed), which needs a disjointness check against the texture and palette: host/lifted ratio at 160 px plain 0.47 to 0.65,
  keyed 0.47 to 0.80. The row loop is a byte lookup, a palette lookup and a store; a wider store did not help it.
- **ThinLTO and PGO, built.** `water_tests` (lifted copies and host kernels) in a Release folder: baseline, `JPT_LIFTED_LTO`,
  `JPT_PGO=generate`, a run that wrote a raw profile (88 KB), `tools/pgo.ps1 -Step Merge` (90 KB `.profdata`, 300 functions),
  and `JPT_PGO=use`. All built with zero warnings, linked with lld-link and passed the differential cases unchanged. Executable
  348 KB, LTO 327 KB, instrumented 552 KB, PGO 352 KB. The runs were made on a loaded machine and show no consistent gain
  (PGO: water step lifted 0.89 to 1.26 ms, span plain lifted 160 px 424 to 362 ns, keyed 426 to 462 ns), so neither is enabled.
- **Occluded Present.** `DXGI_STATUS_OCCLUDED` is a success code. The non-threaded paths returned before the pacer and the
  presented notifications when `hr != S_OK`; they now use `jpt_present_completed` (S_OK and occluded), so a covered window
  still paces. The render-thread path already paced and only skipped the metrics.
- **Guest memory model.** Guest threads run lifted code one at a time under the machine lock, and every hand-over goes through
  the yield hook or an import (a mutex release and acquire), so two guest threads are ordered by synchronisation and plain
  accesses between hand-overs are not a race. The accesses that are one are a host thread's reads or writes of guest memory
  while the guest runs (audio mixing, video decode, workers reading surfaces): neither `volatile` nor a barrier orders those, so
  they need their own synchronisation where they exist. `RECOMP_MEM_PLAIN` therefore adds no race the volatile accesses
  avoided, and the barrier is kept only as an opt-in.

## 64-bit host: texture preparation in row bands, single-pass coverage, draw path measured

Log 601 (gameplay): 86.4 FPS, p95 22.75 ms, p99 25.55 ms, 28.6% of frames over 16.67 ms, present wait 0.07 ms, render
thread busy 0.10 ms and idle 11.47 ms. A frame over budget averages 20.84 ms against 7.86 ms inside it, and grows by lifted
code +8.87 ms, imports +3.93 ms, uploads +0.67 ms and texture preparation +0.59 ms, with 5492 draws and 18.4 texture
uploads instead of 3051 and 1.9.

- **Texture preparation on the workers.** `upload()` (`linux_d3d_target.c`, shared by Direct3D 11 and Vulkan on Windows
  AMD64 and Linux) converts the rows and builds each mip level in row bands through `rw_split_rows`
  (`resource_workers.c`): the guest thread takes the first band and any band no worker has started, each band writes only
  its rows, and a level starts once the one above it is complete. A split needs at least 16384 texels of work per band
  (8192 was slower: 128x128 opaque 13 to 23 us). Binary alpha keeps one coverage pass over the whole level, after the bands,
  from their tallies summed in band order; the tallies are kept per band in locals (a shared per-texel counter made the
  bands slower than one thread). `texture_simd_tests`, best of 12 runs, one thread against bands on 3 workers (RelWithDebInfo,
  shared machine):

  | Texture | Before (one thread) | After (bands) |
  |---|---|---|
  | 256x256 opaque | 33.8 us | 28.2 us |
  | 512x512 opaque | 127.8 us | 74.5-85.8 us |
  | 256x256 colour-keyed | 185.0 us | 109.0 us |
  | 512x512 colour-keyed | 752.8 us | 528.8 us |
  | 128x128 (either) | 9-50 us | unchanged (not split) |

- **Coverage pass.** For colour-keyed textures the level's coverage was restored in up to five passes, one per coverage
  count. Which counts become opaque depends only on the histogram, and at most one count is cut by the dither ranks, so the
  same texels now come from one pass (two with a cut). `d3dt_mip_downsample_reference` keeps the old pass, and
  `texture_simd_tests` compares both on 6000 random levels and the edge patterns: identical.
- **Key-colour fringe.** Texels keyed out of foliage keep their colour (blue in the Industrial Jungle's palettes, the render
  cache's cyan background `0x2210` in impostors), and filtering showed it along leaf edges. `d3dt_fill_transparent` gives each
  alpha-0 texel the mean of the opaque texels around it, on every level of a binary-alpha chain and on the rows of a
  single-level or dynamic upload (all three renderers); alpha and opaque texels never change. Graded-alpha mip chains and
  region uploads use `d3dt_fill_transparent_graded`, which weights every visible (alpha > 0) neighbour by its alpha, so
  soft edges leave no key colour either; binary-alpha fill stays byte-for-byte unchanged. A 256x256 colour-keyed chain
  costs about 0.1 ms more on one thread. `texture_simd_tests` measures it on the Industrial Jungle's 945 keyed textures when
  `JPT_FRINGE_TEXTURES` names a dump of them, and its `test_blended_fringe` checks single-shade leaf clusters over three
  key colours for binary and graded chains with zero contaminated samples.
- **Log line.** `[perf] resources per frame` adds how many textures a frame prepared in row bands.
- **DrawPrimitive, measured.** `linux_d3d_tests` times the device method with a recording renderer: 113-115 ns per call,
  40-46 ns of it the method call. `d3d11_seam_tests` times the Direct3D 11 side of a textured four-vertex fan on WARP:
  122 ns with the render thread, 268 ns without. In log 601 the same call costs about 630 ns, so most of its time is outside
  the host's instructions (cache misses with the game's working set, and the lifted caller); a faster host path cannot remove
  the 3.5 ms of DrawPrimitive in heavy frames.

Not changed, with the evidence:

- **Native geometry.** The submission function `sub_0055B560` is 2392 instructions with many entry aliases, `sub_005588D0`
  and `sub_0055D8B0` about 3000 lifted lines each, and the geometry functions of the request take 0.07-0.45 ms of self time
  each in log 601. A replacement that keeps the registers, flags, x87 and guest stack exact needs a differential test per
  function and new lift artifacts for the three lifts; none was written in this round.
- **memory_raster.** 6623 fallbacks in 6297 gameplay frames, about one polygon per frame, drawn into impostors and work
  buffers; the CPU polygons line shows 0.00 ms. It is not a frame-time cost in log 601.
- **Deferring DrawPrimitive to another thread.** It would move about 0.4 us per draw off the guest thread, but every import
  and host hook that touches the renderer, the target sync or a texture (Lock, Blt, Flip, SetTexture's reference release, CPU
  polygons, text, overlays) would have to wait for the queue first, and texture lifetime would have to follow the queued
  draws. Not started without that ownership model.

Next run: compare the `textures in row bands` count and `texture preparation` of the resources line, and the over-budget
growth from uploads and texture preparation, with log 601.

## 64-bit host: telemetry that was dead, upload causes, worker totals

- **`CPU polygons 0.00 ms` was not a measurement.** On the 64-bit host `draw_polygon` (`linux_d3d_guest.c`) never fed
  `PS_CPU_POLYGONS`; only the x86 path in `cpu_polygons.c` did. The profile of log 601 shows `sub_0055F540` (DrawPolygon)
  at 3.5 to 4.7 ms per frame inclusive in heavy frames, so the polygon subtree is the largest single rasterizer cost and
  the earlier conclusion that memory_raster and CPU polygons were negligible rested on that dead counter.
- `DrawPolygon` is now timed inclusively (its DrawPrimitive submission, span walkers and Locks), and the Lock path of CPU
  polygons has its own timer and a box-pixel counter. Both appear in the `[perf] per frame` line and in the over-budget
  growth list (`DrawPolygon`, `CPU polygon Locks`).
- **Why `adopted` is 0.** A parked texture (1577 in log 601) is taken back only by a new surface whose size, format,
  palette, colour key and content hash match. That happens when surfaces are recreated, as on a level change; log 601 has one
  level. The 42440 uploads are 35137 dirty-rectangle updates of live textures, which adoption cannot affect. The line now splits
  uploads into new, whole, dirty-rectangle and made-dynamic per frame.
- The session summary adds `resource workers: ...` (jobs on workers or run by the submitter, worker busy time, submitter wait,
  queue high water, row splits and their average band count).
- Not compiled or run: the build was not authorised for this change.

### Telemetry for the next measured run (X64-E6A9F3)

Everything below is read-only measurement; no frame is drawn differently. `--perf-log` turns it on; `JPT_PERF_DETAIL=off` turns
the deep part (per-import and sampled draw-stage timers) off and keeps the older counters.

| Question | Where the log answers it | How it is measured |
|---|---|---|
| Where does the GPU timeline of a frame go? | `GPU timeline per frame (...)` after the `[perf]` lines: scene draws, water composition, picture copy and gamma, ambient occlusion with the geometry overlay, window pass, their sum and the whole frame | D3D11: timestamps inside the frame's own disjoint query, read back through the 4-slot ring without waiting. Vulkan: the existing segment timestamps, mapped to the same stages (the water composition is inside the Vulkan scene stage). A wait for the CPU counts in the stage that was open: this is a timeline, not GPU busy time |
| Does DrawPolygon cost what the guest profile says? | `DrawPolygon (inclusive ...)` and `CPU polygon Locks` in the per-frame line | `PS_CPU_POLYGONS` and `PS_RASTER_LOCK` committed once per call on the guest thread; a test fails if a sampled section has no x64 commit site |
| What do the 6623 memory-raster fallbacks cost? | `wall time inside DrawPolygon by outcome` under each polygon kind (1.0.116 only, where the GPU polygon path exists) | two stamps per primitive polygon, split into GPU, CPU after a screen Lock, raster in memory and dropped |
| Why is DrawPrimitive ~630 ns in the game and ~110 ns in the microbenchmark? | `imports of the presenting guest thread` (calls, ms and ns per call of every import, inclusive), `guest DrawPrimitive through lx_target_draw` (validation, preparation, renderer submit), `DrawPrimitive seam around the translation`, `DrawPrimitive translation per hardware frame` (existing stages) | the import trampoline already read the clock twice per import; the profile reuses those reads. One draw in 8 is timed through the host chain and one in 8 through the seam. The sum of the layers against the import's ns per call is the dispatch cost |
| Are the resource workers busy or idle, and is the work split well? | `resource worker balance`: per worker jobs, busy and idle time, queue-to-start wait, longest job, jobs the submitter ran itself | per-worker accumulation under the pool lock the jobs already take |
| Which guest functions are geometry? | the guest CPU profile (`JPT_GUEST_PROFILE`) groups: geometry, visibility and clipping, software rasterization | statistical (one sample in ten in light mode); there are no deterministic call, vertex or mesh counters for the lifted geometry code |

Instrumentation cost, measured by the tests: the sampled draw-stage timers add about 8 ns per draw on the `linux_d3d_tests`
microbenchmark (112 ns with them off, 120 ns on); the exit log prints the same estimate from the machine's own stamp cost.
The import profile prints the cost of one table update (measured at start, hot cache) and the resulting ms per gameplay frame.

Not done, and not claimed: deterministic geometry stage counters (vertex transform, clipping, projection, lighting, fog, visibility;
their VAs are not identified in the lifts and an override per lift would have to be added and verified in each), native or SIMD
geometry, GPU geometry, a geometry or mesh cache, deferred or parallel DrawPrimitive, and impostor cache counters. The GPU stage
split in `vk_win_renderer.c` (the x86 reference host) is not part of the 64-bit build and was not compiled.

## Host-path trims after the deep-telemetry log (X64-F8D3A6)

`.\tools\build.ps1 -Run` starts the game with `--perf-log` (the performance telemetry is part of this development flow only; the
launcher and packaged runs do not carry it). Log 602 was the evidence for this round.

What the log says about the guest thread in gameplay (11.7 ms per frame there): lifted code 7.5 ms, host imports 4.1 ms, and no
single guest function above 0.5 ms self. The host functions that ran most were `fill_unmarked` 0.30 ms, the import trampoline
0.27, `tsync_changed_box_marked` 0.27, `draw_translate` 0.23, `polygon_submit` 0.20, `text_pixel` 0.14, the text layer's `settle` 0.14.
The walkers together are 0.38 ms per frame. The `DrawPrimitive` chain costs 604 ns per call in the game against 69-136 ns hot in
`d3d11_seam_tests` and 88 ns in `linux_d3d_tests`: the difference is cold caches, so shaving instructions out of it moves the game
little, and only a path that touches less code and data per draw would.

Changed (each covered by a headless test, none measured in the game):

| Change | Where | Evidence |
|---|---|---|
| The marked compare decides each tile row's runs once and reuses them for its 32 pixel rows (it asked for every tile on every pixel row) | `tsync_changed_box_marked` | `linux_d3d_tests`: a whole 2560x1440 surface with half its tiles marked, 579 us before (the per-row walk, reproduced in the test), 364 us after, same box; a random-region test compares it with a per-pixel reading of the tile kinds (300 cases) |
| The scaled viewport box is kept for the values it came from | `viewport_box` in `linux_d3d_target.c` | four divisions per draw less; `linux_d3d_tests` checks that a changed viewport is a new scissor |
| An aliased game font drawn on RGB565 stores the foreground colour directly | `text_pixel` in `linux_gdi32.c` | the existing text tests (same pixels as before) |
| The text layer restores marker runs eight pixels at a time | `settle` in `text_layer.c` | `linux_gdi_tests`: 400 random boxes against the pixels that were there and the ink written |
| The keyed span walkers (`walk_keyed`, `walk_lit_keyed`) store with a select instead of a branch | `span_kernels.c` | `water_tests` differential against the lifted code, byte for byte; timing on the shared machine moved within its noise (keyed over plain 1.20 before, 1.05-1.10 in three later runs) |

Looked at and not done:

- SIMD pixel loops for the walkers: the pixel work is 1 ns per pixel at 160 px and the walkers are 0.38 ms per frame in total, most of it
  per-call setup (15-20 ns a row at 8-16 px). The texel index and CLUT loads are gathers; nothing in the loop is arithmetic-bound.
- A native rewrite of the large lifted rasteriser and geometry functions (`sub_0055B560` 7037 lifted lines, `sub_00526100` 4700,
  `sub_00555BB0` 4064, `sub_005588D0` 3043): their self time is 0.1-0.5 ms each, flat across hundreds of functions, and an exact
  x87 reconstruction cannot be validated here without running the game.
- Deferred `DrawPrimitive`: the renderer already batches until a state or texture change; a second recording layer would have to keep
  the texture-upload ordering (`settle_batch_texture`) and the animated water texture's per-frame writes exact, which only a
  gameplay run can confirm.
- Parallel geometry or rasterisation on the resource workers and GPU geometry: the lifted code shares guest state, and the draws are
  already on the GPU.

The next `-Run` log shows whether the tile-row compare and the text changes moved `fill`, `settle`, `text_pixel` and
`tsync_changed_box_marked` in the hottest-host-functions lines.

## Draw batching at the source (X64-K7D9B2)

`DrawPrimitive` was the largest import (3947 calls and 2.38 ms per gameplay frame, 604 ns a call in the game against 69-136 ns hot in
`d3d11_seam_tests`). The renderer already merged consecutive draws of equal state, but it did so one guest call at a time, with guest
code running in between, so its code and data were cold at every draw. `lx_target_draw` now records plain draws and replays them
together.

Ownership: the target layer (`linux_d3d_target.c`) owns the recorded draws until they are replayed. A draw is recorded when it is an
unindexed triangle list, strip or fan of up to 256 vertices, outside the sky layers and the sky pass, whose texture has no lit
override and is not a water surface; anything else flushes the record and takes the direct path, so the order of everything the
renderer sees is the guest's. Each recorded draw owns a copy of its vertices (the guest reuses its buffers), its render state
(`state_of`), its scaled viewport and a reference on its texture surface; consecutive draws with the same state, viewport, vertex
layout and texture join one group, expanded to one indexed triangle list in the order drawn. A single draw replays exactly as it was
called.

Flush points: the thunk dispatcher (`guest_thunks.c`, `ht_batch_hook`) replays the record before any import that is not batch-safe.
`DrawPrimitive`, `SetTexture`, `SetRenderState`, `SetTextureStageState`, `BeginScene`, `EndScene` (since X64-P7D4A9, below) and the
heap calls (`free`, `malloc`, `calloc`, `realloc`, `operator new`, `operator delete`) are batch-safe; every other import, including
`Lock`, `Unlock`, `Blt`, `Flip` and `Release`, is a barrier. The entry points the host reaches without an import (GPU polygons, CPU access marks, fills, text boxes,
texture overrides, effect settings, clears, flips, detach, reset) flush too. A texture written by the guest or freed is therefore
uploaded or destroyed only after the draws that used it, and the held surface reference keeps a texture the device let go of alive
until its draws are replayed. A change of the renderer's generation re-resolves the textures of the record at replay.

A state epoch (`lx_draw_epoch`, bumped by the three batch-safe state writers) lets a draw that follows another with no state write
skip the state, viewport and texture work; a draw after a write recomputes them and still joins the group when nothing changed.

Renderers: D3D11 (`draw_guest`) and Vulkan (`draw_tl`, D3DTLVERTEX layout) replay through their own entry; the batching is asked for
at boot unless `JPT_DRAW_BATCH=0`, and a draw is recorded only while the renderer of the moment has one of them (X64-N6F2C8 below). The Vulkan replay is covered by the recorder test, not by a Vulkan
run.

Measured headless (not in the game):

| What | Result |
|---|---|
| Draw cost after other code used the caches (WARP seam, `d3d11_seam_tests`), per draw: one call each / runs of 8 calls after one pass / one indexed call per run of 8 | after 64 KB of other memory 240 / 158 / 75 ns, after 512 KB 313 / 150 / 89 ns, after 4 MB 845 / 254 / 194 ns (hot: 143 / 127 / 42 ns) |
| Warm cache, recorder renderer, through the device method | 96 ns direct, 61 ns recorded and replayed |

The cold-cache explanation of the 604 ns is therefore measured, not assumed: the same call costs 143 ns hot and 313-845 ns after other
code ran, and replaying together or merging brings it back toward the hot figure. How much of it the game gets depends on how many
draws sit between two barriers and how many share a texture; the next `-Run` log shows it in the `DrawPrimitive` row of the import
profile (the replay is charged to the import that triggers it, usually `Lock` or `Flip`) and in the renderer's
draw counters.

Covered by `linux_d3d_tests` (recorder renderer, both renderer entries): the triangles, state, texture and scissor of a scene
with every primitive type and state change are identical with and without batching and arrive in fewer calls; a texture written by
the guest, replaced and freed between draws; more draws than a group or the buffers hold and more texture changes than groups;
refused draws, and which imports flush.

Accounting. The replay runs inside whichever import flushes the batch (Lock, Flip, a texture write), so the import rows
move cost from `DrawPrimitive` to those imports. Two sections of the existing metrics (`perf_sections`, reported by the per-frame
line, the slow-frame "largest" list and the perf-detail section rows) keep the whole cost in one place: `DrawPrimitive recording`
(one call in eight is timed and scaled) and `DrawPrimitive replay` (the renderer's submission included, so it overlaps the
"D3D11 submission" row). Their sum per frame is what to compare with the old `DrawPrimitive` import row (2.38 ms per frame in log 602); the
summary line `DrawPrimitive batching` at exit gives draws per group, groups per flush and ns per draw in total. `lx_d3d_stats` no longer
flushes: it is read from the renderer's logging, which may run off the guest thread.

Review of the batch against the hazards listed for it (each is a test in `linux_d3d_tests`, both renderer entries): every import that is
not a draw, a state or texture write, a scene bracket or a heap call flushes first (Release, Lock/Unlock, Blt, GetDC, Flip); a group holds a
reference to its texture surface until it is replayed, so a Release between record and replay cannot free it; texture content changes
are announced by those same imports, so a recorded `texture_id` cannot be replaced while a group holds it; a renderer generation change
re-resolves the textures at replay; sky, water, lit overrides and anything above 256 vertices go the direct way; groups stay under
60000 vertices so the indices are 16 bit; strips and fans become lists in the triangle order the direct path draws (the recorder hash
test compares the triangles); `JPT_DRAW_BATCH=0` is the internal fallback and the default is on whenever the renderer has a
guest-vertex draw.

### Occlusion pass without the sort (`sub_0055DD20`)

`sub_0055DD20` (`polygon_partition.c`) takes the render polygon array, collects the polygons flagged for the occlusion test
(`+0x71` and `+0x73` set) and the occluders (`+0x71` set, `+0x73` and `+0x74` clear), sorts the occluders by the depth key at `+0x60`
with the STL sort, and flags again, with a recomputed projected area, each candidate whose screen rectangle overlaps an occluder that
reaches past the candidate's near depth. The sort only lets the search stop at the first occluder that ends before the candidate
starts: the answer is whether any overlapping occluder exists, which does not depend on the order, so the host keeps the occluders'
rectangles and keys in contiguous arrays and scans them directly (scalar, SSE2, or AVX2 when CPUID leaf 7, OSXSAVE and XCR0 allow
it). The projected area is accumulated as the lifted body does it (a double per step, a float store per step, then the scale at
`0x006474D4`), and every write is made after every read, so a vertex pointer into the routine's own frame or the polygon array hands
the whole call to the lifted body untouched. The same fallback runs for an alias entry, scratch that cannot grow, or a yield that the
scan would cross. Eax, ecx, edx, the flags and the x87 values are dead at the one call site (`0x0051B4BE`) and are not reproduced; the
backedge count leaves out the sort's.

`water_tests` runs the lifted body, the same C at the other optimisation level and the host pass on random polygon arrays (up to 400
polygons, rectangles and depths that overlap often, depth keys with the top bit set, vertices as screen floats or arbitrary bits,
every x87 rounding mode, yields, a vertex in the frame) at the scalar, SSE2 and AVX2 levels: 17290 candidates flagged again, 14301
left clear, no difference beyond a NaN's payload in the arbitrary-bits group (the lifted code compiled two ways differs there as well).
Measured on a 400-polygon array with 40 candidates and 360 occluders, warm: lifted 19.8 us, scalar 5.0 us, SSE2 3.7 us, AVX2 2.9 us per
call. These are synthetic figures; no in-game number exists for this change.

Not done in this round, with the reason:

- Native reconstruction of the large lifted rasteriser and geometry functions (`sub_0055B560`, `sub_00526100`, `sub_00555BB0`,
  `sub_005588D0` and the rest of the list). The profile is flat (each is 0.1-0.5 ms self per frame, 3 ms for all fifteen), so the
  gain of a faithful rewrite is bounded by a fraction of that, while each needs exact x87, flag, stack and yield reproduction that
  only the lifted code and a gameplay run can confirm. The STL sort they share with `sub_0052A9D0` is native since X64-N6F2C8 (below).
- Meshes, matrices, GPU transforms and static geometry or index caches: the host sees only pre-transformed `D3DFVF_XYZRHW` vertices
  (other formats are refused), so the transform, clipping and lighting live in the guest functions above and there is no mesh or
  matrix on the host side to cache or move to the GPU.
- Parallel `DrawPrimitive`: the work left per draw after merging is the vertex copy (about 40 ns a draw in all, hot, for a run of eight); a
  job on the resource workers was not built or timed against that, so no gain is claimed for it.

## Batching in the game, occlusion pass capacity, polygon sort (X64-N6F2C8)

### Why log 603 showed `DrawPrimitive recorded 0.00 + replayed 0.00`

The boot (`linux_boot.c`) turned the batching on only when `o->gpu`, the recorder renderer the test suites inject, had a guest-vertex
entry. The game never sets `o->gpu`: it chooses its renderer later, from the settings (`lx_settings_load`, `lx_vk_configure`, then
`lx_d3d_set_gpu`). The batching was therefore off in every game run since it was added, while every suite, injecting a recorder, saw
it on. The boot now asks for it from `JPT_DRAW_BATCH` alone, and each draw is checked against the renderer of the moment: with none
yet, a lost one or one without a guest-vertex entry the draw goes the direct way and counts as refused for the renderer. The early
batching (target layer, before the renderer) stays separate from the D3D11 renderer's own texture-array batching
(`D3D batches per hardware frame`), which is unchanged.

Two flush points came with the activation: before the guest thread hands the machine to another guest thread (`lx_blocking_begin`
calls `ht_batch_flush`), so recorded draws are replayed by the thread that recorded them; and before a draw whose texture has to be
uploaded or recreated (a new renderer generation, a dirty or stale copy), so the draws recorded against the old copy are replayed
first. `GetCursorPos` is no longer batch-safe (it runs the host UI loop); the batch-safe imports now also include `VirtualAlloc`,
`VirtualFree`, the `Heap*` calls, `GetTickCount`, `timeGetTime`, `QueryPerformanceCounter`, `QueryPerformanceFrequency`,
`GetAsyncKeyState`, `GetKeyState` and `__RTDynamicCast`.

Log lines: at boot `early DrawPrimitive batching: on, ...` (or `off (JPT_DRAW_BATCH=0)`, or waiting for a renderer); at exit
`early DrawPrimitive batching (target layer, before the renderer; ...)` with draws, eligible draws, recorded draws, refusals by reason
(indexed, renderer, primitive, size, sky, scene, format, memory, target, override, water, texture), replayed draws, groups, draws
joined, average and largest group, flushes by reason (import, release, direct, full, device, scene, clear, frame, CPU access, texture,
upload, renderer), the imports that flushed most, and the record and replay cost. `linux_d3d_tests` runs the game's order (batching
asked for before any renderer, the renderer chosen afterwards, lost, replaced, asked for after the renderer, off) and checks each
counter; 666 checks pass.

### Occlusion pass (`sub_0055DD20`) in large frames

In log 603's heaviest window `sub_0055DD20` still had 0.655 ms per frame of self time, about what the lifted body cost in log 602
(0.667 ms). While the host pass runs, the profiler charges its time to the caller, so self time under `sub_0055DD20` is time in the
lifted body: the calls were falling back. The pass refused frames of more than 4096 polygons and gameplay frames reach about 9600;
the yield fallback cannot fire in the game, which installs no yield hook. The scratch now grows with the largest frame (up to 262144
polygons), the pass charges itself in the profiler, and every fallback is counted by reason and logged at exit
(`polygon occlusion pass (sub_0055DD20): ...`). Large frames with many candidates and occluders sort the occluders by depth (radix sort
of the key at `+0x60`) and scan, per candidate, only the prefix deeper than it; the thresholds come from `water_tests`
(SIMD from 512 candidates and 2048 occluders, scalar from 64 and 512).

| `water_tests` benchmark, x64, warm, per call | Lifted | Best host pass |
|---|---|---|
| 400 polygons, 40 candidates, depths overlapping | 17.5-18.3 us | AVX2 scan 3.3-4.6 us |
| 1500 polygons, 150 candidates, depths overlapping | 128-173 us | AVX2 scan 15-16 us |
| 1500 polygons, 375 candidates, depths spread | 150-305 us | AVX2 scan 32-50 us, depth-sorted 32-56 us |

Differential (`water_tests`): every strategy at every SIMD level against the lifted body, frames up to 1500 polygons; no difference on
finite inputs.

### Polygon sort (`sub_0052B250`, `sub_0052B340`, `sub_0052B3B0`)

The engine's STL sort of render polygon pointers by the unsigned key at `+0x60` (the quicksort loop with a median of three, the
insertion sort of the first 16 pointers and the unguarded insertion sort of the rest), called by `sub_0052A9D0` every frame and by the
lifted body of `sub_0055DD20`, is native (`polygon_sort.c`). Each guest read, write, push and pop happens in the lifted order, so eax,
ecx, edx, the flags, the backedge count, the saved registers and the stack below the return address end as the lifted bodies leave
them, aliasing included. When nothing the quicksort writes (the array, its own stack) holds a key or a slot of the array, it reads each
key once into host arrays and runs the same steps there, writing the array back at the end. A yield hook or an alias entry hands the
call to the lifted body. Exit line: `polygon sort (sub_0052B250/0052B340/0052B3B0): ...`.

| `water_tests` benchmark, x64, warm, best of three | Quicksort loop, lifted / native | Whole sort, lifted / native |
|---|---|---|
| 200 pointers | 1.8-1.9 / 1.5 us | 3.2-3.4 / 2.2-2.3 us |
| 1000 pointers | 17.0-17.5 / 10.2-10.8 us | 27.4-28.4 / 15.9-16.6 us |
| 4000 pointers | 203-206 / 133-149 us | 270-293 / 198-200 us |

The gain is modest because the work is mostly reading keys through pointers; these are synthetic figures and no in-game number exists
yet. Differential (`water_tests`, strict mode: every register, flag, backedge and byte, the stack included): random, sorted, reversed,
organ-pipe, all-equal and duplicate keys, shared polygons, keys inside the array being sorted, arrays inside the stack window, ranges
of every size and reversed bounds; no difference, and the three together leave every full array ordered. `tools/kernel_unicorn.py` runs
the exported cases through the game's own x86 code: 60 of 60 identical for each of the three.

### Parallel work, GPU and caches: what was examined

- Capture compares and fills at Flip already run in row bands on the resource workers (`changed_box`, `tsync_capture_fill` with
  `tsync_tile_bands`); nothing serial was left there.
- Replaying recorded draws on another thread: D3D11 records through one deferred context owned by the render thread, and texture
  resolution (`texture_for`) issues renderer operations during recording; a second producer would need a second command stream and
  ordering against texture uploads, so it was not built.
- GPU transform, persistent vertex buffers, geometry and topology caches, instancing: the guest consumes the screen-space results of
  its own transform (the rectangle and depths at `+0x4C`..`+0x60`, the area at `+0x34`) in the occlusion pass and the depth sort before
  it draws, and the host receives only `D3DFVF_XYZRHW` vertices, so the transform cannot move to the GPU without the guest losing the
  values it reads.

## Scenes joined, growing batch buffers, polygon submission (X64-P7D4A9 / X64-H8C3F2)

### Scenes joined across EndScene and BeginScene

Log 604: 148666 of the 198625 batch flushes came from `EndScene`, about 15 per frame; the game opens and closes many scenes per frame
on the same device and render target. `EndScene` only closes the scene and `BeginScene` only reopens the renderer's frame (idempotent
while it is open); neither reads or writes anything a recorded draw depends on. Every real dependency between two scenes is an import
that still replays first: `Lock`/`Unlock` and `Blt` of the target or a texture, `Flip`, `SetRenderTarget`, `GetDC`, `Release`, a state
read, a texture upload or re-creation, a hand-over of the machine to another guest thread. Both are therefore batch-safe now: draws
recorded in one scene stay recorded across `EndScene` and join the next scene's draws (the same group when state, texture and viewport
match). `BeginScene` on another device or another target replays first (counted as `scene`), and so does a draw whose target differs from
the recorded one. The replay cost does not disappear: it moves from `EndScene` to the next barrier, with fewer flushes and larger groups.
Exit line: `... | N scenes joined to the draws of the scenes before | buffers X MB (G growths) | ...`.

### Batch buffers sized by the workload

The record buffers (groups, vertex bytes, 16-bit indices) start at 512 groups, 1 MB and 256K indices as before and double on demand up
to 4096 groups, 8 MB and 2M indices (about 13 MB at most, held for the session and reused); a failed allocation replays as before
(`buffers full`). Log 604 had 15483 such flushes with the fixed sizes. Strip, fan and list indices are written straight as the 16-bit
list instead of through a 32-bit scratch copy.

`linux_d3d_tests` (668 checks): `EndScene` keeps the draws, `BeginScene` on the same device and target joins the next scene to them
(one group of five draws replayed by the next barrier import, counted under its name), 700 texture changes and 2.2 MB of vertices grow
the buffers with no `buffers full` replay, and every earlier batching check (identical triangles, state order, texture lifetime) still
passes with the barrier after the scene.

### Polygon submission (`sub_00559240`) self time

The profiler's self time under `sub_00559240` (0.43-0.56 ms per frame in log 604's heavy windows) is the host kernel's own work:
`polygon_submit.c` sets the profiler's current function to itself, the device methods it calls are import thunks charged to the import
rows, and it falls back to the lifted body only on an alias entry or more than 4096 vertices. `water_tests` puts it at 80-110 ns per
polygon plus about 32 ns per vertex (the lifted body takes 2.1-3.0x as long). The kernel no longer calls the lift's `_alloca_probe` for the vertex
buffer below one page (fewer than 128 vertices): it writes the return address and ecx the probe pushes, tests the new top word and
leaves eax, ecx, esp and the flags as the probe's `ret` does; from a page up it still calls the lifted probe (page loop and yield).
Checked byte for byte: `water_tests` differential (all cases identical), Unicorn against the original x86 at the game's control word
(210 of 210), `linux_overrides_tests` through the x64 host (423 checks). The benchmark on the shared machine (best of five) moved within
its noise; no gain is claimed for it.

### Examined and not built, with the evidence

- Joining draws with different textures in the early batch: the renderer already joins them in texture arrays (`draws joined across
  textures` 1127 per frame in log 604). The sampled replay costs 134 ns of seam state work (D3D11 batch breaks on state changes
  included), 146 ns of translation and 32 ns after it per group; a multi-texture group would save only the per-group entry work
  (about 30-50 ns), because the per-texture slot and layer work stays.
- Parallel vertex and index conversion of the replay: a flush holds about 70 groups of about 60 vertices (4400 vertices, 10-15 us of
  conversion), while the resource workers take 8 us on average from queue to start and their submitters waited 23 us per wait in log
  604; the split would cost more than it saves. Replaying on another thread needs every renderer call of the guest thread (textures,
  locks, the D3D11 deferred context it records into) serialised against it.
- GPU transform, lighting and fog, geometry caches: the guest reads the screen-space results of its transform (`+0x4C`..`+0x60`,
  `+0x34`) before drawing; the polygon submission's lighting and fog bytes go only to `DrawPrimitive`, but moving them to a shader
  would change the vertex format of both renderers and the byte rounding the engine applies. The host sees new `D3DFVF_XYZRHW`
  vertices for every draw, with no stable mesh identity, so a converted-geometry cache would have to hash each draw's vertices, which
  costs about as much as converting them.
- Native rewrites of `sub_0051B550`, `sub_0055B560`, `sub_00526100`, `sub_00555BB0` and `sub_005588D0` (1600 to 7000 lifted lines
  each, nested lifted calls, alloca and string copies) were not attempted in this round.

## Upstream references

These were read for ideas only; no code was copied.

| Project | Commit read | Licence | What was used as a reference |
|---|---|---|---|
| hedge-dev/UnleashedRecomp | `700bbd2c0d33` | GPL-3.0 | `UnleashedRecomp/gpu/video.cpp`: render queue and thread, dirty-state flush, XXH3 pipeline cache, copy bypass, `WaitOnSwapChain`, GPU timestamp profiler. Lot 3: commit `aaad10d` (copy bypass: a render-target copy deferred until its source is written again), `11d0fd2` (copies and resolves as draws), the shipped pipeline-key list precompiled on threads, per-frame retirement of resources and bindless indices, the copy-queue texture uploads |
| renderbag/plume | `230c502dfe9c` | MIT | swap-chain present wait (DXGI waitable object, Vulkan present ID); Lot 3: queue-family selection for copy queues, descriptor-indexing feature detection and flags |
| rt64/rt64 | `d9817c68ffd7` | MIT | `rt64_workload_queue`, `rt64_buffer_uploader`, `rt64_texture_cache` (hash dedup, deferred deletion), `rt64_framebuffer_renderer` (GPU tile copies instead of readbacks), `rt64_raster_shader_cache` (ubershader while specialised shaders compile); Lot 3: `rt64_render_worker`, the texture upload thread and its versioned descriptor slots, bounded compile thread counts |
| Zelda64Recomp/Zelda64Recomp | `b65c482ed672` | GPL-3.0 | `patches/transform_ids.h`, actor and camera transform tagging, `input_latency.c`, `src/main/rt64_render_context.cpp`; Lot 4: `actor_transform_tagging.c`, `camera_transform_tagging.c` (per-actor ids, skip flags on teleports, camera prediction error as a discontinuity) |
| Lot 4 re-reads | rt64 `d9817c68ffd7`, plume `87ca1476b40d`, UnleashedRecomp `4d0ca156021e` | as above | RT64 `rt64_vertex_processor`, `rt64_transform_processor`, `rt64_buffer_uploader`, `rt64_render_worker`, `RSPProcessCS.hlsl` (model-space vertices transformed and lit in a compute shader, transform matching for interpolation, no instancing); plume buffer descriptors and suballocation by offset; UnleashedRecomp guest vertex and index buffer mirroring, fan and quad index patterns, the guest's own instancing |

UnleashedRecomp and Zelda64Recomp are GPL-3.0. Their code must not be copied unless the project adopts GPL-3-compatible
terms.

## TL vertex loops as lift regions (X64-J8E4B2)

The per-vertex loops that build the D3D TL vertices (fog alpha from the depth table, screen offset, z clamped below 1,
rhw, colour, texture coordinates) into the array at `0x738348` are host functions now, as lift regions of the 1.0.116
lift: `lift_region_0055C933` (Gouraud colour) and `lift_region_0055CAC4` (flat white) in `sub_0055B560`, and
`lift_region_0055DB7A` in `sub_0055D8B0`. One routine in `src/host/lift_regions.c` serves all three with each copy's
frame cells. The loops call `_ftol`; a region may now hold a call to `_ftol`'s thunk (`0x00626B92`), which the host
function does itself (truncation; the alpha is below 256), and no other call. The host function runs only when every
byte the loop reads is apart from the vertex array and the stack zone it writes, and when the loop cannot cross a yield;
otherwise the lifted loop runs.

`water_tests` (win64) runs each loop extracted from the generated function against the host function over random
polygons (1 to 128 vertices, shared vertices, a second polygon, fog tables of 1 to 64 entries, extreme and non-finite
values) and the aliasing and yield cases: 10596 finite cases identical, 0 different. Best of three, lifted / host ns
per polygon:

| loop | 3 | 4 | 8 | 16 | 64 vertices |
|---|---|---|---|---|---|
| Gouraud (`0055C933`) | 101 / 57 | 137 / 70 | 267 / 107 | 576 / 186 | 2233 / 739 |
| flat (`0055CAC4`) | 127 / 78 | 147 / 80 | 318 / 132 | 552 / 190 | 2324 / 683 |
| `sub_0055D8B0` (`0055DB7A`) | 106 / 62 | 105 / 64 | 244 / 108 | 450 / 179 | 2196 / 634 |

The lit loop of `sub_0055B560` (`0x0055B93E`..`0x0055C17B`, lighting and the material table's first-use call) is still
lifted. The Spanish and Brazilian lifts keep all three loops lifted, since regions apply to the 1.0.116 lift only.
No game log has measured them yet. (Both limits are lifted in the next section.)

## Lit and material TL loops, and regions in every lift (X64-C9F7A2)

Two more loops are host functions: `lift_region_0055B931`, the lit loop of `sub_0055B560` (fog alpha, then diffuse and
specular colour per vertex from the material), and `lift_region_0055904E`, the loop of `sub_005588D0`, which uses the
same routine as the other three with the output in `esi` and the z scale of an object. The lit loop's one other call,
`0x0050C9C0` (the material table's first use), is never made by the host: it declines when the table is missing, and the
lifted loop allocates it.

Regions apply to all three lifts. `tools/guest_map.py` maps each region's first and end address, and `lift_hooks.py`
accepts a build's stretch only when its bytes give the 1.0.116 fingerprint once their addresses are put back, so the
five regions are installed in the Spanish and Brazilian lifts too. The shared TL routine is inlined into each region, so
each loop is compiled for its own frame and exit (7 to 10% less at 3 and 4 vertices).

`water_tests` (win64): 11796 finite cases identical, 0 different; with infinities and NaNs, no difference beyond a NaN's
payload. `tools/kernel_unicorn.py` runs each region of the original x86 from the exported cases: 550 of 550 identical
under the game's control word `0x027F`. Median of 15 batches, lifted / host ns per polygon (one run on a shared
machine):

| loop | 3 | 4 | 16 | 64 vertices |
|---|---|---|---|---|
| Gouraud (`0055C933`) | 117 / 71 | 125 / 75 | 558 / 224 | 2205 / 772 |
| flat (`0055CAC4`) | 99 / 69 | 139 / 79 | 554 / 206 | 2344 / 742 |
| `sub_0055D8B0` (`0055DB7A`) | 100 / 70 | 143 / 84 | 537 / 210 | 2337 / 793 |
| `sub_005588D0` (`0055904E`) | 92 / 74 | 147 / 90 | 544 / 227 | 2180 / 802 |
| lit (`0055B931`) | lifted | 260 / 212 | 1010 / 687 | 3929 / 2474 |

The lit loop at 3 vertices ran between 0.83x and 1.03x natively, so the host declines it there (6 ns) and the lifted loop
runs.

Measured and not integrated:

- Fog of a vertex list (`sub_0051CF90`, `0x0051D71D`), scalar, SSE2 and AVX2: about twice as slow as the lifted loop at
  3 to 200 vertices.
- Vertex copy without fog (`sub_0055D430`, `0x0055D7F8`): 21 ns against 16 ns at 3 vertices, even at 16.
- Packed SSE2 position and three colour channels at once: within run to run noise.
- A worker per polygon: handing a job to an idle worker takes 23 us at the median and 66 us at the 90th percentile
  (`resource_tests`), against 0.07 to 0.9 us for a polygon's TL loop.

GPU TL construction, geometry caches and the terrain functions are unchanged. No game log has measured any of this.

## Mesh point transform (X64-W8D3F6)

`sub_0048F760` (mesh vertices to camera space, with each vertex's outcode when clipping) has a host body in
`src/host/geometry_kernels.c`: scalar, SSE2 and AVX over four vertices at a time, in the lifted addition order and with the
frame, registers, flags and backedges of the lifted body. It computes the perspective camera's outcode itself, and calls
the lifted function when the camera is another class, the data overlaps the frame or the output, a value is not finite or
a yield is due. 36 of 36 exported cases are identical to the original x86 under the game's control word `0x027F`.

`water_tests`, median of 15, lifted / AVX ns per call (Windows, clang-cl; one run on a shared machine):

| vertices | 8 | 24 | 64 | 256 |
|---|---|---|---|---|
| clipping | 177 / 76 | 556 / 140 | 1495 / 319 | 6179 / 1188 |
| no clipping | 62 / 46 | 178 / 75 | 481 / 149 | 1949 / 527 |

With GCC the lifted loop without clipping is faster at 8 vertices (32 against 38 ns); every other size is faster natively.

Built, measured and removed:

- The perspective outcode alone (`sub_00633720`): 17.3 ns against 8.7 ns lifted.
- A host scan at the head of the mesh polygon loop (`0x0051B746`) that drops inactive, back-facing and off-screen
  polygons: x1.38 with nothing kept, x0.96 with 23 % kept, x0.62 with all kept.
- A host scan at the head of the depth sort's overlap loop (`0x00526345`): x1.1 to x1.2 over rejected entries, and about
  100 ns more for each entry it has to hand back.

A hook inside a lifted loop pays for flushing registers and flags at every arrival, and the lifted C of these loops is
already close to native, so rejection scans do not pay.

Not built in this round: additional parallel geometry work, GPU geometry, geometry caches, terrain-specific code and
changes for frame-time spikes. No game log has measured the mesh point transform.

## Stable terrain

Every build enables this path on Direct3D 11 and Vulkan. Set `JPT_STABLE_TERRAIN=0` to compare with the original terrain.
The game still evaluates its adaptive terrain. At the first matching draw for each camera transform, the renderer
tries to draw the full WTD mesh from persistent buffers. The vertex shader applies the game's camera transform,
near and far clipping, projection and fog. Material coordinates come directly from the WTD vertices.
Only a successful submission covers the remaining terrain fans for that transform. If the camera does not match
or the renderer refuses the mesh (including Vulkan devices without clip distances), the renderer keeps the game's
clipped fans and recovers their quad coordinates from camera space. The full mesh can increase GPU work.

The game can split a terrain polygon during depth sorting and redraw both pieces to restore occlusion.
The renderer matches these pieces by terrain flags and a texture already handled on the same device for
the current camera transform. It checks the submitted vertices against each piece's current vertex list
and keeps the game's depth bias when sampling the world-space materials.
Any other draw of a terrain page that the game bound in the same frame, after the full mesh or a terrain fan was
drawn on that device, is drawn from the materials at the fan's screen position. Terrain pages are used only by the
terrain. If that draw fails, the game draws its own page, so the screen keeps its coverage and occlusion. The terrain
summary in the log counts both cases. Whether this removes the texture changes seen while moving still needs
in-game testing.

On the 64-bit host, with Direct3D 11 or Vulkan, software polygons are tested against the scene's depth (docs/ARCHITECTURE.md), so
the ground, the trees and every other mesh in front of them hide them without being drawn again, and the terrain fans of
that overlap are left out. Where the renderer cannot do that (the x86 host), the ground alone is drawn again: after each
software polygon is drawn into the scene, the renderer draws the full mesh again inside that polygon's
screen edges, keeping only the ground in front of the polygon's plane. It uses the game's prerasterised terrain depth
bias (1.0025), tests depth without writing it and keeps those pixels marked as ground for AO. The terrain fans the
game accepts again for that overlap are left out, so where an object meets a slope the boundary follows the full mesh
at every level of detail. An open batch of CPU spans is flushed before this draw and reopened after it, as for
textured polygons. If the draw is refused, the rest of the frame uses the game's fans. The terrain summary counts
these polygons, draws, fans left out and failures.

At level load, a 256 by 256 grid indexes overlapping material triangles in height order. The GRF can contain
objects outside the WTD square. Only triangles meeting the square enter its spatial index. The minimap clips
to its own playable bounds. Each material has a texture array slice with alpha-weighted mipmaps within a 32 MB
array budget. The placement picture also has a separate mip chain.

Each pixel tests the candidate triangles at its perspective-correct position. The texture gradients come from
the world position and each triangle's UV planes. Filtered colours are premultiplied so the palette key contributes
no colour; their alpha is divided back out before applying coverage. Layer coverage is sampled at mip level 0, the
original texels, so a layer that is opaque at a point stays opaque at every distance instead of fading into the
layers below as averaged mips would make it do. Remaining coverage passes through to lower layers and finally to the
placement picture. `ao_fog_tests` and `vulkan_render_tests` check a keyed top layer over a blue lower layer at two
mip levels; `terrain_activation.c` checks that real Industrial Jungle points, including face 97061, keep their
level-0 coverage across the mip chain.

The game draws the first terrain frame while the port checks the polygon stream. The renderer then holds the initial
static light fixed. Moving shadows are measured against the last full raster at each grid point, so restoring
that raster clears the shadow even if its brightness differs from the fixed light. Only the dirty rectangles
still contain light indices on a partial update. The renderer fills gaps from neighbouring texels. Static lighting
in these areas can depend on which terrain pages the game generated first.

The grid, triangles, material slices and light live in `terrain_native.c`. Each world load gives the GPU resources
a new serial, including a Quick Load. A campaign Restart reloads the scene and keeps the current world.
If the materials cannot be read, the grid has no usable triangles or the level has no terrain square, the game draws the ground. Collision
and software rendering stay with the game. Vulkan's startup prewarm includes the terrain material pipelines: fans use
`TL_VERT` + `TERRAIN_MATERIAL_FRAG` + `terrain_mat_pl`, the persistent mesh uses `TERRAIN_VERT` + `TERRAIN_MATERIAL_FRAG` +
`terrain_mat_pl` when clip distances exist, and bindless or other material keys are refused. `vulkan_render_tests` requires
those keys to start from the prewarm list with no first-use creation. `tests/terrain_activation.c::compare_patch` accepts
patch differences geometrically: the inverse camera transform must keep each sampled world point within 1e-4, colour changes
must sit within 0.02 world units of a triangle edge or 0.02 texel of the covering triangle's texel boundary, and triangle
interiors allow two channel levels. The tests check that the path is on by default, that `JPT_STABLE_TERRAIN=0`
disables it and run the full activation path in every build configuration; the Release Vulkan terrain fixture passes those checks and the offscreen
parity cases. The visual results in Beach and Industrial Jungle still need verification in gameplay.

## Terrain vertices and polygon lighting (X64-K8D4F1)

The vertex loop of the terrain transform (`sub_0049FC80`, `0x0049FD3E` to `0x0049FE4B`) is a lift region in
`src/host/geometry_kernels.c`: it walks the whole triangle list, moves each still-marked vertex to camera space (SSE2 for two
components and the six outcode signs, in the lifted addition order) and computes the perspective camera's outcode itself. It
returns to the lifted loop, at a triangle's head, when the camera is another class, data overlaps the frame, a value is not
finite or a yield is due. 41 of 41 exported cases are identical to the original x86 under `0x027F`.

`water_tests`, Windows clang-cl, median of 15, lifted / host ns per list with every vertex marked, which is how the function
enters the loop:

| triangles | 8 | 32 | 128 | 512 |
|---|---|---|---|---|
| P core | 186 / 116 | 549 / 314 | 2349 / 1241 | 7755 / 4095 |
| E core | 263 / 153 | 872 / 469 | 3337 / 1956 | 10981 / 6710 |

With no vertex left to transform it is faster on a P core and about 10 % slower on an E core.

`polygon_submit` (`sub_00559240`, already native) computes a vertex's three colour channels at once with SSE2 and adds the
ambient and lit colours with a saturating byte add. The two builds run alternately on one core, median of four runs, host ns
per call before / after:

| vertices | 3 | 4 | 10 | 40 |
|---|---|---|---|---|
| P core | 140 / 132 | 174 / 159 | 339 / 310 | 1209 / 1103 |
| E core | 151 / 141 | 202 / 174 | 368 / 312 | 1366 / 1216 |

Built, measured and removed: rounding the four edges of `render_bounds` with one `cvtps2dq` (no measurable change).

Not built, with what stands in the way:

- Parallel geometry: the guest transforms and draws one mesh at a time inside its traversal. A 256-vertex mesh takes about
  1.1 us and a 512-triangle terrain list about 4 us, against about 23 us to hand a job to a worker.
- GPU geometry and geometry caches: the CPU clips, splits and sorts the transformed polygons before any draw, so a GPU
  transform would need a readback, and no stage between the mesh data and the transform repeats work worth keeping.
- A fix for the long frames: in the 606 session an over-budget frame grows mostly in lifted code (+9.8 ms) with the draw
  count (1328 to 2338 per frame). No single host path was shown to grow faster than the scene.
- The rest of the mesh, sort and raster functions: their hot loops call back into the guest, or run too few iterations per
  entry to pay for a region.

No game log has measured these changes.

## Long frames, workers, index patterns, per-vertex lighting (X64-F3A8D2)

### Changes

- `file_readahead.c`: when the game opens a `.tpa`, `.spz`, `.grf` or `.pid` file for reading, a thread of its own reads it
  once into the operating system's file cache (768 MB at most). In log 607 the three longest frames spent 61 to 73 ms with
  the machine released and each had file reads; that the reads were the wait is inferred, not shown. The log now names the
  import of a release of 20 ms or more on the presenting thread, and file reads of 20 ms or more.
- The Windows profiler no longer suspends the guest thread while it does not hold the machine: log 607 has a 28.5 ms
  suspension of a thread that was blocked outside it.
- The text layer finds the end of a claimed run with `memchr`.

### Measured and not kept

- Occlusion pass candidates split over three resource workers (`water_tests`, AVX2): x0.11 to x0.35 up to 134 candidates,
  x0.74 to x0.96 at the game's average (1322 candidates, 35 occluders), x0.85 to x1.15 at 750 by 750. The whole pass is
  about 0.036 ms per frame.
- Fan indices from a precomputed pattern plus the base vertex (SSE2): at 3 to 5 vertices 1.93 to 2.16 ns per call against
  1.43 to 1.57 ns for the loop (32-bit), and 1.29 to 1.48 against 1.17 to 1.36 ns (16-bit); faster only from 6 vertices.

### Not built

- Fog and lighting in a shader: removing both from `polygon_submit` lowers its cost per vertex from about 26 to about
  13 ns, the most such a path could save. It needs new vertex attributes through the draw batch and both renderers, and
  single-precision shaders would not reproduce the x87 double rounding of the fog and colour bytes.
- Geometry caches: no stage found between the mesh data and the draw repeats work that costs more than checking it is
  unchanged.

No game log has measured these changes.

## GPU colour shading, replay thread, geometry caches (X64-G8C2F5)

Both paths were off by default in this round; they are on now (see the next section). It also replaces what is said
here about fog, the validation of the replay thread and the non-finite fog case.

### Polygon colours in the vertex shader (`JPT_GPU_SHADE=0` turns it off)

`polygon_submit` leaves each vertex's colour lighting to the vertex shader: the two colour words carry the light scale, the
fog factor and the index of a material in an append-only table of 1024. The shaders (Direct3D 11 and Vulkan) round with
integer operations to the bytes the processor path computes. Fog, position, depth, clipping and order stay on the processor.
A draw that cannot go shaded (renderer without the shader, table full, scale out of range) gets the colours computed into its
vertices first.

- Differences measured: none. `d3d11_seam_tests` (WARP) and `vulkan_render_tests` (Windows, RTX 4070; 0 of 16384 pixels,
  largest channel difference 0). Linux has no Vulkan driver in the test environment, so its pixels were not compared.
- `polygon_submit` in `water_tests`, processor against shaded, 3 to 40 vertices: x1.12 to x1.34 (Windows), x1.10 to x1.28
  (Linux).

### Replay thread (`JPT_REPLAY_THREAD=0` turns it off)

Once a draw batch holds 32 groups and the thread is idle, the groups go to it while the guest keeps recording; the guest
never waits to hand them over. A flush, any operation that changes the renderer, present, resize, gamma and shutdown wait
for it, so two threads are never inside the renderer. It needs 4 logical processors and covers both renderers.

- Synthetic benchmark in `linux_d3d_tests` (75 groups, each with 4 us of guest work and 0.6 us of renderer time): 347 us per
  flush on one thread, 315 us with the replay thread, on Windows and Linux. It measures the hand-off, not a renderer or the
  game. In log 607 the whole replay took 0.96 ms per frame, which bounds what can overlap.
- Splitting vertex conversion over the resource workers was not built: it is a small part of the replay (about 3% by
  estimate), less than the hand-off costs.

### Geometry caches: not built

`water_tests`, `sub_0048F760` with 40 points per call (the average of log 607), AVX:

| | whole transform | split into x, y, z and widened |
|---|---|---|
| no clipping codes | 50 ns | 11 ns |
| clipping codes | 96 ns | 9 ns |

Only the second column is independent of the camera (another run gave 107 and 18 ns). Log 607 has about 179 calls per
frame, so a cache of converted meshes saves at most 2 to 3 us of a 10.7 ms frame, before the cost of knowing that a mesh is
unchanged. Results of the transform
change with the camera matrix. Draws reach the renderer in screen space after the processor's clipping and sorting, so there
is no static vertex buffer to keep on the GPU unless transform, clipping and sorting move there too.

### Non-finite inputs and validation

- `water_rows` hands a row with an infinity or NaN among its inputs to the lifted body: a NaN reaches a clamp that keeps its
  sign, which depends on the operand order the compiler picked. The check costs 2.74 to 2.81 us per 256-texel row on Windows
  and 1.61 to 1.71 us on Linux. The kernel was already no faster than the lifted row; it is installed for the refraction it
  observes.
- `occlusion_test` does the same when a plane side is a NaN, as long as it has not yielded the machine yet (after a yield the
  call cannot start over unseen).
- One `polygon_submit` case of the full run still differs beyond a NaN's sign, on Windows and Linux: its fog factor comes
  from a non-finite entry of the fog table. The game's table has 1024 entries; scanning it on every polygon was not added.
- `linux_profile_tests` failed because its busy fixture spent its time inside the clock calls; the fixture now does its own
  work between them. The assertion is unchanged.
- The read-ahead thread now yields drive priority, stops while memory is low and counts read errors. It still reads each file
  once per run, up to 768 MB in total.

## Fog in the vertex shader, replay thread on real renderers, geometry caches measured (X64-B7E4D9)

Both are on in every build; `JPT_GPU_SHADE=0` and `JPT_REPLAY_THREAD=0` turn them off for comparisons. Until 2026-12-19 only
the development run had them on. Its game logs 705 to 728 hold the evidence: in log 728 (Direct3D 11, 61,634 frames) 85.5% of the
draw groups were drawn on the thread, which overlapped the game for 4734 of its 4871 ms, and the waits took 137 ms in all.
No log compares the same route with them off. The session log states which paths were requested and, at exit, what each did.

### Colours and fog in the vertex shader

The shader now looks the fog up in the game's own table (up to 16 tables, only appended to), from a position quantised to
1/2048 of an entry. Only the fog alpha may differ from the original, by one step of 255. A vertex goes back to the processor
when its table cannot hold that bound (adjacent entries too far apart, non-finite values), when its position is `-0.0` or
2^31 and above (the original does not truncate those), or when the material table is full. Position, depth, texture
coordinates, clipping, order and guest logic are unchanged; vertices keep their 32 bytes.

| fog pass, pixels that differ (always by 1) | of |
|---|---|
| Direct3D 11, WARP: 127 | 16384 |
| Vulkan, RTX 4070: 152 | 16384 |
| Direct3D 11, RTX 4070, whole draw path, 16-bit read back: 0 | 2304 |
| Vulkan, RTX 4070, whole draw path, 16-bit read back: 6 | 2304 |

Without fog, 0 pixels differ in all four. `polygon_submit` in `water_tests` (Windows), processor against shaded:

| vertices | 3 | 4 | 10 | 40 |
|---|---|---|---|---|
| processor, us | 0.137 | 0.169 | 0.326 | 1.054 |
| shaded, us | 0.111 | 0.131 | 0.244 | 0.734 |

1000 polygons of 24 vertices up to the read back on the real renderers cost the same either way within the noise of the runs
(Direct3D 11 573 to 600 us against 581 to 627 us).

### Replay thread

`linux_d3d_tests` now drives it over Direct3D 11 (with and without its render thread) and Vulkan without a window: the same
pixels as one thread with parts of 32, 64, 128 and 256 groups, with a texture rewritten between its draws, the back buffer
locked mid-scene, a texture released with its draws in flight, the renderer closed and created again and the thread stopped
with a part in flight. Present and a real device loss are not covered headless.

600 draws, each its own group, 1.5 us of guest work each: one thread 993 to 1147 us, parts of 64 groups 1090 to 1136 us.
Most runs gain 3 to 4%; some are slower (parts of 32 with short flushes, Direct3D 11 with its render thread). Parts are now 64 groups, shorter flushes stay on the guest's thread, and the exit log gives
the share of groups drawn on the thread, its time, the waits, the overlap and why work stayed serial.

### Geometry caches: not built

- Dynamic vertex and index buffers are already persistent (Direct3D 11 `NO_OVERWRITE` rings, Vulkan mapped rings).
- Vertices reach the renderer in screen space, after the processor's transform, clipping and sorting: none of them is
  independent of the camera.
- The built-in fan and quad index buffers of other renderers serve draws issued one by one. Here polygons of different sizes
  are joined into one indexed draw.
- All the index work a persistent buffer could remove (`d3d11_seam_tests`: polygons of 3 to 6 vertices, 8 to a call) is
  3.4 ns per polygon, 3.9% of the draw call translation (87 to 89 ns on WARP), about 34 us in a frame of 10,000 polygons, and
  only a batch of equal polygons could reach it.

### Non-finite fog and validation

- `polygon_submit` starts over in the lifted body when a fog factor is a NaN, unless it already yielded the machine. The
  full `water_tests` run passes on Windows and Linux, and on Windows no kernel case differs beyond a NaN's payload or sign.
- The timing bound of `linux_d3d_tests` that had been raised is now a comparison within one measurement, with no factor.
- Linux has no Vulkan driver in the test environment: the Vulkan pixels above are from Windows.

## Readbacks of software polygons that only store, and the occluder test

A session of 70,000 frames spent 11.2 s in GPU readbacks asked by the Locks of three software polygon functions
(`0x005705D0`, `0x00572560`, `0x005C4930`), about 0.3 ms each. Each one made the processor wait for the card. The walkers
they call reach only two spans (`0x0063F360`, `0x0063DE90`), which skip texel 0 and store the rest without reading the
screen. They are now in the store-only list of `host_policy.c` with two of the same family (`0x005C0DE0`, `0x005C3E00`), so
their Locks read nothing back.

`occlusion_test` (`0x00630D90`) was the hottest host function in gameplay, 0.223 ms per frame. An occluder has at least four
planes, and nearly every occluder refuses a visible box at its first corner, but at a plane that varies. The kernel now
tests the first corner against four planes at once (SSE2, same order of operations) and leaves every other case to the loop
it had: a NaN, a yield that is due, or a corner behind all four planes. `water_tests` compares it with the lifted body and
has a benchmark of a box in sight of 24 occluders. Neither change has been measured in game.

## Terrain polygons the mesh already covers

The stable terrain draws the whole ground at the first polygon of the game's terrain batch (`sub_0055D8B0`). The other
polygons, about 540 a frame in the same session, still went through the record lookup, the fog of each vertex and a
DrawPrimitive that the host then dropped; the function cost 0.334 ms per frame with what it calls. `stable_terrain.c` now
moves the loop past them from the vertex region it already observes. A polygon whose raster has not been seen goes through
the loop, so that its page stays known to the host, and each raster does again once every 64 frames. The game still builds,
measures and sorts the list, which its occlusion pass reads. The terrain line of the exit log counts the polygons left out
this way. `geometry_bridge_tests` runs the loop as the game does. Not measured in game yet.

## Ground the game no longer prepares

With the mesh drawing the whole ground, the game still listed, transformed, textured and clipped about 540 triangles a frame
(0.59 ms in the same session, with the quad tree update that stays). `stable_terrain.c` replaces the list (`sub_0049F3D0`)
while the mesh draws the ground on the 64-bit host. It holds the triangles of:

- every terrain texture a moving shadow lies on, lay on in the last frame, or still darkens in the host's light map
  (`terrain_native_moving`), so the shadows of creatures, vehicles and objects keep moving and leave nothing behind;
- up to three places of the ground in view in the last frame. One polygon reaching the terrain batch draws the mesh.

The render of the ground (`sub_0051CF90`) is replaced too: when no polygon of a short list stays in view, the same call runs
again with the whole list before anything is drawn, and the next 8 frames use whole lists. A frame whose ground the mesh
did not draw goes back to them for 240 frames. The exit log counts all three. `geometry_bridge_tests` covers the rules on an
emulated quad tree in the three versions. Not measured in game yet.

## Walk over the scene's partitions

The renderer's recursive walk over the partitions (`sub_00519B20`, 0.51 ms of its own per frame in the same session) is
native in `scene_walk.c` up to the decision to keep or leave out a partition: range, camera volume and occluders. A
partition that is left out, the common case, returns without the lifted body; one that is kept enters it right after the
tests, with the frame it expects. Always-face shapes, unknown partition kinds and volumes, and more than 1000 occluders stay
with the lifted body. `water_tests` walks random trees with both and compares calls, memory and registers. Not measured in
game yet.

## 64-bit host: BeginFrame's Lock

`CScreenRenderDWI::BeginFrame` (`0x0055F1D0`) Locks, copies the surface's address and pitch and Unlocks. The 64-bit host took
that Lock for a write: every frame it filled a whole-screen marker copy and compared the whole screen, and found no changed
pixel. The Lock is now inert, as `FlushBatch`'s already was and as the 32-bit host's deferred Lock ends when nothing touched
it. The first Lock or GetDC that does write captures only what it needs; each line of the game's text announces its box
before the text layer saves the pixels under it, so the saved ones are the captured ones.

Measured in one custom level (logs 750 and 751, Direct3D 11, 1080p, processor-bound, different routes): `IDirectDrawSurface::Lock`
0.107 to 0.021 ms per frame, pixels compared 2.11 to 0.07 Mpx per frame.
