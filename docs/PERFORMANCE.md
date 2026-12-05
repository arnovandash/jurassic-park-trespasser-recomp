# Performance measurement and the renderer roadmap

This page covers what the port measures about frame pacing and renderer work, how to compare two builds on the same
scene, what Lot 1 of the Graphics & Performance update found and changed, what Lot 2 (render thread, frame queue,
low-latency presentation, frame rate limit) implements, Lot 3 (resource workers, shader cache, copy accounting), and
Lot 4 (the Vulkan build and metric corrections, resource job accounting and admission, the geometry pipeline analysis),
and Lot 4B (async texture preparation removed, Performance optimizations, World Detail).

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
- **`--perf-log`**: the same two lines for every 5 s window, next to the existing D3D11 `perf-detail` breakdowns.
- **F6**: off, FPS, performance overlay, off. The launcher's "Frame counter" setting still starts in FPS mode; the
  performance mode is for the session only. The overlay shows the last completed second.

GPU timestamps and the Vulkan renderer's CPU timers run only while the F6 performance overlay is shown or `--perf-log`
is given (on Windows Vulkan, also with `JPT_VULKAN_STATS=1`). They switch on and off at the next frame. Results are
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

One setting replaces Threaded rendering, Frame queue, Low latency mode, Async resource preparation, Shader cache and
Bindless textures. `src/common/jpt_perf_policy.c` decides for both hosts:

| Part | Off | On | Why |
|---|---|---|---|
| Render thread | off | on; Direct3D 11 only with the driver's own command lists | runtime-emulated deferred contexts replay serially on the immediate context: extra recording for nothing |
| Frame queue | 1 | 1 | no measurement showed 2 better; 2 adds a frame of delay |
| Low latency | off | off | its wait lowers the frame rate; `--low-latency on` for comparisons |
| Shader and pipeline caches | off | on | cold starts compile 20 shaders and create pipelines inside frames |
| Workers (shader compilation, pipeline prewarm) | none | 1-3 threads | only start-up work; no per-frame jobs |
| Vulkan bindless | off | on when the device supports it | removes batch breaks for the 17th texture array; same pixels; conventional descriptors otherwise |

Off is the default until manual runs show On helps. The detailed command-line options remain for controlled
comparisons and are logged as such.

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
| mesh LOD | the game's | finer levels twice as far | always the most detailed |
| terrain mesh error at 480 lines (near / far) | 4 / 12 | 3 / 9 | 2 / 6 |
| terrain own textures to | 750 m | 1000 m | 1000 m |
| distance hysteresis once drawn | none | 10% | 10% |
| scene heaps (polygons) | 80000 | 120000 | 160000 |
| terrain heaps | 4x | 6x | 8x |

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

1. Direct3D 11, VSync Off, Frame rate limit Unlimited, World detail Standard: Performance optimizations Off, then On.
2. Direct3D 11, the faster of 1: World detail Standard, High, Maximum, with screenshots (the system's screen capture, for example Win+Shift+S)
   from the same spots: a tree line at 50-150 m, rocks and buildings at 100-300 m, terrain towards the horizon.
3. Vulkan: the same as 1 and 2 once.

Compare the `[perf] gameplay` line, the `World Detail` exit line, `image cache` and `pop-in sources`, `address space
... (peak ...)` and the `[terrain]` lines. No gain is claimed before these runs.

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
