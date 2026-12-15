# Analysis of the English disc

Everything here was read from the disc image and the executable with headless tools.
Nothing was installed, launched or opened. Reproduce with `tools/extract_game.py` and
`tools/analyze.py`.

## Disc image

| | |
|---|---|
| File | `trespasser.iso` (a disc image of the UK retail release, volume `Trespass_UK_116`), 652,992,512 bytes |
| SHA-256 | `04e26e7a8fc88bd3956e0854cc71335e408e064e9e56a907bb7a15b9373b6afd` |
| Volume | `Trespass_UK_116`, created 1998-10-19, ISO 9660 with Joliet names |
| Contents | 1,698 files, 650,641,485 bytes |

| Directory | Files | Bytes | What |
|---|---:|---:|---|
| `/` | 9 | 1.7 MB | `SETUP.EXE` (7 KB launcher), `Ip.exe`, `Autorun.inf`, readme, help |
| `setup/` | 15 | 10.2 MB | three game builds, `setup95.exe` installer, runtime DLLs, DirectX setup stubs |
| `setup/DirectX/` | 1,424 | 47.4 MB | DirectX 6 redistributable |
| `data/` | 53 | 514.2 MB | levels (`.scn` `.grf` `.pid` `.spz` `.wtd`), audio packs (`.tpa`) |
| `data/menu/` | 198 | 77.2 MB | 175 `.tga`, 18 `.ddf` dialog definitions, 4 Smacker videos, `mouse.bmp` |

Levels on the disc: `as`, `as2`, `be`, `ij`, `it`, `jr`, `lab`, `sum`, `TestScene`, `TestScnNght`.
The executable also names `pv.scn`, which is not on the disc.

## Executables

| File | Size | SHA-256 |
|---|---:|---|
| `setup/tpassp6.exe` (Pentium Pro/II, **the target**) | 2,568,192 | `d88bb548d8f7c893de2d5a2ffb69fa513a3d75b7e5c336990b63ec5cad5679ed` |
| `setup/tpassp5.exe` (Pentium) | 2,592,768 | `9c2f46098307fac2a3689616657c615f67a2113584f09290d5e489e538991816` |
| `setup/tpassk6.exe` (K6 / 3DNow!) | 2,367,488 | `701701f7b6bedd263bc36c4ed3e2379aed743af929075c6490b22138ce6acbd3` |
| `setup/setup95.exe` (installer) | 1,851,392 | `a6daf9f2b7384d3a9167f5d461dacee66f8d184db55ec9f4f62ba47a64175f41` |
| `setup/MSVCRT.DLL` | 254,005 | `fb6260b07c05bdbcb6928156da514be5b6b69f095b335692ba46c561d85bd5f8` |
| `setup/MSVCIRT.DLL` | 77,878 | `647f7534aaaedffa93534e4cb9b24bfcf91524828ff0364d88973be58139e255` |
| `setup/SMACKW32.DLL` | 96,256 | `f9b2fdb5ebc8e659c7ac132c213fcfd2eb059a1195a129121bb68ca21699e5e1` |
| `setup/Processor.dll` | 32,768 | `c421754f95961bde4a843dec7c3170bbb22bda256f543c3ae05a5104af9a72fd` |

## The target: `tpassp6.exe`

```
Format        PE32, i386, Windows GUI, MSVC 6.0 linker
Version       1.0.116 "Trespasser Pentium Pro build", OriginalFilename trespass.exe
Timestamp     1998-10-09 17:06:31 UTC
Image base    0x00400000, SizeOfImage 0x00347000
Entry point   0x00626BE2 (CRT startup) -> WinMain 0x0040E2E0 -> 0x0040DB10
Stack / heap  1 MB reserve each
Relocations   none: the image only works at 0x00400000
Exports, TLS  none
```

| Section | VA | Virtual size | Flags |
|---|---|---:|---|
| `.text` | 0x00401000 | 0x239DB0 | code, execute, read |
| `SelfMod` | 0x0063B000 | 0x009B75 | code, execute, read, **write** |
| `.rdata` | 0x00645000 | 0x017474 | read |
| `.data` | 0x0065D000 | 0x0E4408 | read, write (0x11000 on disk, the rest zero-filled) |
| `.rsrc` | 0x00742000 | 0x0044B8 | read |

No packer and no copy protection: ordinary entropy (6.57 on `.text`), entry point in `.text`,
no protection sections. C++ exceptions are not used (no `__CxxFrameHandler` import); structured
exception handling is (`_except_handler3`, around the body of `WinMain`).

### Imports: 297 functions, 11 DLLs

| DLL | Count | Resolved on this Windows 11 by |
|---|---:|---|
| MSVCRT.dll | 79 | `SysWOW64\msvcrt.dll` (a KnownDLL, so the disc copy is never used) |
| USER32.dll | 75 | system |
| KERNEL32.dll | 59 | system |
| GDI32.dll | 30 | system |
| MSVCIRT.dll | 26 | the disc's `MSVCIRT.DLL`, placed in `game/` (Windows no longer ships it) |
| smackw32.dll | 14 | the disc's `SMACKW32.DLL`, placed in `game/` |
| ADVAPI32.dll | 6 | registry only |
| LZ32.dll | 4 | system |
| DDRAW.dll | 2 | system (`DirectDrawCreate`, `DirectDrawEnumerateA`) |
| WINMM.dll | 1 | system (`joyGetPosEx`) |
| COMCTL32.dll | 1 | system (ordinal 17) |

Checked statically against the export tables of the 32-bit DLLs installed here: **297 of 297
resolve**, and so do the imports of `MSVCIRT.DLL` (48/48), `SMACKW32.DLL` (114/114) and
`Processor.dll` (45/45). Loaded at run time by name rather than imported: `processor.dll`,
`DSound.dll`, `A3d.dll`, `ddraw.dll`.

Five imports are data, not functions (`_acmdln`, `_adjust_fdiv`, `cout`, `cerr`,
`filebuf::openprot`). `_ftol` and the `_CI*` math helpers take their operands on the x87 stack.

### SelfMod

39,797 bytes, 10,245 instructions of which 2,615 are x87. It is not generated code: the
routines are complete in the file, and they write constants into their own instructions
(`lea eax, [label]` followed by stores) before running the inner loop.

- 33 routines are entered from `.text`, all by direct `call` (272 call sites). No `jmp` enters it.
- `.text` holds 18 distinct absolute addresses inside it and `.data` 10.
- Its only calls out go to `0x00626B57` (`atexit`, nine sites: static-local registrations).
- No `fs:` access, no MMX/SSE.

### Instruction set

Pure x86-32 integer plus x87. No MMX, SSE or 3DNow! in the P6 build. Nine sites use `DC D8`,
an undocumented alias of `fcomp st(0)` that capstone refuses to decode; see
`config/decoder_fixups.json`.

### C++ metadata

RTTI is intact: 513 type descriptors, 363 vtables, 362 classes, 1,467 virtual methods.

## What the game needs to start

Traced statically from `WinMain` (`0x0040DB10`):

1. Registry key `HKLM\Software\DreamWorks Interactive\Trespasser`, opened with full access and
   created if missing. About fifty values live there (video, audio, key map).
2. One instance only: mutex `DWI Trespasser MUTEX`.
3. `processor.dll` must report a Pentium Pro class CPU, otherwise a message box and exit.
4. Value `Installed` must be non-zero, otherwise an error dialog and exit.
5. **The media check**: `<Data Drive>data\menu\tpassintro.smk` must exist
   (`GetFileAttributesA`). If not, a "insert the CD" dialog loops. This is a presence test on a
   file, not copy protection.
6. Free disk space on the drive of `Installed Directory`, plus existing `*.swp` files, must
   cover `SwapSpaceMb`.
7. Then DirectDraw and video-driver selection, the window, and the menu.

`Data Drive` and `Installed Directory` are path prefixes written by the installer. Level data
is read from `<Data Drive>data\`, menus from `data\menu\`. The game writes `*.swp`,
`AutoSave.scn`, `error.log` and several optional `*.txt` logs into its working directory.

So a working layout is: the executable and its three DLLs in one directory, the disc's `data\`
tree beside them, and both registry paths pointing at that directory. `tools/extract_game.py`
builds exactly that in `game/`.

## Differences from the reference project

[sp00nznet/trespasser](https://github.com/sp00nznet/trespasser) documents its disc in
`docs/RECON.md`. It publishes no hash, so identity is established field by field.

| | Reference | This disc |
|---|---|---|
| ISO size | 744,597,504 | 652,992,512 (volume `Trespass_UK_116`) |
| `UPDATE\tresp1_1\PatchEXEOnly.exe` (1.1 patch) | present | **absent** |
| `tpassp6.exe` size | 2,568,192 | 2,568,192 |
| Timestamp | 1998-10-09 17:06:31 UTC | identical |
| Image base, entry point | 0x00400000, 0x00626BE2 | identical |
| Section table (5 sections, VAs, sizes) | as in RECON.md | identical |
| Imports | 297 from 11 DLLs, same per-DLL counts | identical |
| RTTI type names | 513 | 513 |
| SelfMod references from `.text` / `.data` | 18 / 10 distinct | 18 / 10 distinct |
| `tpassp5.exe`, `tpassk6.exe` sizes | 2,592,768 / 2,367,488 | identical |

Every published property of the target matches. The discs differ around it: this one is a
different pressing and carries no 1.1 patch, so only retail 1.0.116 is available here.

The reference's function count (11,122) is lower than ours (17,912 entries: 11,785 function
starts and 6,127 alias entries, 145 of them inside SelfMod) because pcrecomp's recovery was
improved after that count was published.

## Verified renderer and format details

- **Object rotations.** `GroffIO.cpp::pr3Presence` builds `CRotate3(d3XAxis, rx) * CRotate3(d3YAxis, ry) * CRotate3(d3ZAxis, rz)`. With `CRotate3`'s quaternion/matrix convention and `CPresence3::v3Trans`, a local point is mapped by `Rz * Ry * Rx` (column-vector order), matching `jpt_groff_rotation` and `tests/terrain_activation.c::game_rotation`. `tools/scn_triggers.py` and the generated minimap geometry now use the same matrix, including the rotated trigger AABB.
- **PID texture entries (56 bytes).** Offset 20 is bits per pixel, 28 is `iTransparent`, 32 is `iBumpMap` (a `CSet` bit mask), 36 is occlusion, 40 is the palette index or `0xFFFFFFFF`, and 48 is the 64-bit hash. For 16-bit textures with a nonzero bump flag and a palette, the engine uses `CPixelFormatBumpmap`: the palette index is the top six bits (`pixel >> 10`, `iSHIFT_COLOUR = 6 + 4`); other 16-bit entries use the default 4444 format. Auditing every installed `*-130.pid` found only bump values 0, 1 and 16: `be` has 7,864 entries (3,212 bump-16 and 52 bump-1, all 16-bit palette-bump; 4,594 8-bit; 6 16-bit 4444), `ij` 15,224 (8,294/88; 8,382 palette-bump; 6,837 8-bit; 5 4444), `it` 16,753 (5,593/67; 11,088 8-bit; 5 4444, with three 20-entry bump palettes) and `jr` 14,523 (7,806/90; 6,621 8-bit; 6 4444); the test scenes also carry 256-entry palettes. All bump-flagged entries have a palette, and no palette index is invalid after `.spz` expansion. The minimap decoder follows this rule and `tests/test_minimap_map.py` audits the retail headers and palette matrices.
- **Transparency and key-colour fill.** The engine keys out pixel 0; the modern renderers generate filtered alpha chains. Binary-alpha levels keep their exact coverage with ordered dithering, and every alpha-0 texel takes the colour of its visible neighbours so key colours (blue, cyan or black) do not fringe filtered foliage. Graded-alpha chains and region uploads use the same rule weighted by neighbour alpha; the shared `d3d_translate.c` path serves Direct3D 11 and Vulkan on both platforms. `tests/texture_simd_tests.c` checks binary and graded leaf clusters over three key colours for zero contaminated samples.
- **Terrain materials and light.** The original terrain renderer draws terrain textures through an overhead orthographic placement pass (transparent linear copies with a one-texel border), sizes material pages from projected texel scale with power-of-two dimensions and `1.414`/`0.5` resolution hysteresis, and lights the TIN with Gouraud triangles. `CQuadRootTIN::d3GetNormal` accumulates both the west and south neighbour slopes into the Y term and uses `+x`/`+y` on the owning node; `stable_terrain.c::bake_light` reproduces that arithmetic. Static shadows are copied before the CLUT is applied and moving shadows restore that copy over dirty rectangles; `terrain_native.c` stores the same per-texel baseline. Terrain transparency is the binary pixel-0 key in the original; the native-material path keeps each layer's coverage at the original texels (mip level 0) while filtering its premultiplied colour through the alpha-weighted mipmaps, so an opaque layer never becomes translucent with distance and filtered colours carry no key colour.
- **Stable terrain runtime switch.** The non-Release default and `JPT_STABLE_TERRAIN=0/1` are runtime policy; feature paths inside `stable_terrain.c` are no longer compiled out in Release when the environment enables the path.
- **Terrain validation and Vulkan prewarm.** `tests/terrain_activation.c::compare_patch` classifies differences geometrically instead of counting them: sampled screen points go back through the inverse camera transform, must keep their world position within `1e-4`, and colour changes are accepted only near a triangle edge (`0.02` world units) or the covering triangle's texel boundary (`0.02` texel); interiors allow two channel levels. Vulkan's startup prewarm now includes terrain material pipeline keys for fans (`TL_VERT` + `TERRAIN_MATERIAL_FRAG`) and for the persistent mesh (`TERRAIN_VERT` + `TERRAIN_MATERIAL_FRAG`, only when clip distances exist); `tests/vulkan_render_tests.c` requires those keys to be prewarmed with no first-use creation.
- **OpenTrespasser renderer fixes.** The historical `TexturePackSurface` dangling link, `Clut` copy/delete mismatch, `FastBump` divide-by-zero and UI buffer clear belong to the replaced C++ engine classes or to code paths the port does not reimplement: the host owns GPU textures by surface, device generation and world generation; its bump lookups are table-only and its custom-level lighting normalizes every vector with a zero-length guard; the 640x480 UI canvas is cleared to unwritten texels before each frame. Level transitions invalidate parked textures, terrain pages, geometry batches and water masks by world generation, exercised by `ao_fog_tests`, `vulkan_render_tests` and the minimap cache tests. The unscaled 640x480 UI path remains original lifted code and is covered only by manual visual checks.
