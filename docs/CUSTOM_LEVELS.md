# Custom levels

Levels and fan missions made by the community, imported in the launcher's **Custom Levels** page and played with the
installed game version selected on the **Play** page; there is no second selector. Nothing is added to or replaced in
`game\versions`.

## Import

ZIP, 7z, RAR or an extracted folder; the format is read from the file's contents. RAR is read by the launcher's own decoder
(`launcher/rar_*.cpp`): RAR 2.0 to 4.x and RAR 5 archives, solid or not, with the methods of RAR 2.0 (LZ and audio), 2.9 (LZ,
PPMd and the standard filters: x86, Itanium, delta, RGB, audio) and 5.0 / 7.0 (LZ with the delta, x86 and ARM filters); every
file is checked against its CRC32 or BLAKE2sp. Encrypted files or headers, archives split in volumes, the methods of RAR 1.5,
filters that are not the standard ones and dictionaries over 256 MB are refused as unsupported: extract such an archive and use
Import Folder. A RAR is expanded once into a temporary folder that is removed after the import. A 7z block up to 128 MB is
expanded in memory; a larger one is decoded as a stream into a temporary folder when its coders allow it (Copy, LZMA or LZMA2,
with at most one x86, ARM, ARM Thumb, PowerPC, SPARC or delta filter), otherwise it is refused above 768 MB. When a file of the
package cannot be read, the analysis says so (unreadable, damaged, unsupported) instead of judging its levels. A package is unpacked and checked in a staging folder first, so a failed or cancelled import leaves nothing behind.

A level that is already extracted does not need an archive: Import Folder reads that folder and installs a copy of the files the
level needs under `user_data\custom_levels\<package>`, which is what the port plays. The folder chosen is only read, never moved or
changed. The copy keeps the package's saves, settings and checks apart from everything else, and takes disk space of its own; Delete
removes it and keeps its saves. To play a folder where it is, without a copy, use Link External Folder ([Linked folders](#linked-folders)).
The game itself is installed from a disc image or from a folder of the game ([LAUNCHER](LAUNCHER.md#import-game)).

| | Import Folder | Link External Folder |
|---|---|---|
| level files | copied into `user_data\custom_levels\<package>` | read where they are, never copied |
| the folder chosen | read once, can be deleted afterwards | read every time the level plays: it must stay where it is |
| several packages in it | refused: choose one | each one is linked on its own |
| removing it | Delete removes the copy | Unlink forgets the folder; nothing in it is deleted |
| saves, records, checks | in `user_data` | the same, in `user_data` |

| Refused | |
|---|---|
| paths | absolute, drive, `..`, reserved names, the same name twice (any case), a file where a folder is, more than 16 folders deep |
| links | symbolic links and reparse points |
| size | archive 1 GB, file 512 MB, package 2 GB, 8192 entries, 7z block 768 MB when it cannot be streamed, RAR dictionary 256 MB |
| contents | encrypted or unknown archives, no Trespasser `.scn` |

Level data, texts, pictures and Trespasser CE scripts (`.nut`, never run unless a level needs them) are kept; everything else
(programs, libraries, other scripts, ATX or CE components, shipped saves) is left out, counted and named with the reason in the
manifest. In a package that an earlier version installed without its `.nut` files, a level whose world names a script class is
`LIMITED COMPATIBILITY` (`CE_SCRIPT_FILES`) until the package is imported again; its other levels are not. A package with the same
files as an installed one is refused as a duplicate.

### Compatibility

Every level of a package is in one of three states, judged on its own: a sibling never changes it.

| State | Colour | Meaning | Play |
|---|---|---|---|
| `READY` | green | the automated scan found no known problem | **Play** |
| `LIMITED COMPATIBILITY` | yellow | the level uses something the port does not have, or whose effect it cannot confirm, and the game can leave it out without risk | **Play Anyway**, after a warning |
| `INVALID / UNSAFE` | red | a file it needs is missing or damaged, a format or a limit the engine cannot take, or a security problem | never |

`READY` is the result of an automated scan: no known blocking issue was found. It does not mean the level was played, or that its
scripts, triggers, graphics and performance behave as intended.

One classification decides the state everywhere: the importer, the listing, Play, the compatibility report and the game read
it from `src/common/jpt_level_compat.c`, never from translated text. Each problem has a stable code (`UNSUPPORTED_ACTION`,
`MISSING_REQUIRED_TERRAIN`, ...) and a kind; a level takes the most restrictive state of its problems. A code that is not classified
there is `INVALID / UNSAFE` until it is.

| Kind | State | Problems |
|---|---|---|
| missing feature | limited | ActionType 99 that names no `ScriptAT` class, or in a level whose scripts get no VM (the action does nothing); ATX jumps, projectiles, plugins (programs are never run) and rules in `ATXconfig.ini`; `MaxAiActivateOnRenderDist`; Trespasser CE script functions the port does not have yet, scripts it cannot plan or that an earlier version left out (the level runs without a script VM, never with a stub); texhw over a texture the engine draws on the CPU or whose sides are no powers of two (the level's own texture stays); STARS and METEORS sky layers (not drawn) |
| cannot be confirmed | limited | a `Script` or `ScriptAT` that names a class no readable script declares while a script of the package cannot be read (`SCRIPT_UNCONFIRMED`); a file a readme names that is nowhere, a readme instruction that cannot be followed, two files for one game path, pictures that are not 8 bit uncompressed BMP (the grey texture or the game's stands for them), settings files that are unreadable, set twice, in conflict or with a value that is not one of the key |
| note | ready | what only informs: a level the package leads to and does not include, some textures missing, a `Script` or `ScriptAT` that names a class no script of the package declares or one of the other kind (`SCRIPT_UNRESOLVED`: that object goes without the script and the level's other scripts run, as in Trespasser CE; the import log names it and the launcher shows nothing) |
| missing required file | invalid | a world, terrain data or texture set the level cannot be built without; none of a world's textures found |
| damaged file | invalid | a scene or world that cannot be read, an index past its table, two files told apart only by case |
| incompatible format | invalid | a scene format newer than 26, curved bump maps that the texture set lacks (the engine would build them from nothing), a feature the runtime cannot leave out |
| engine limit exceeded | invalid | content beyond the engine's limits (see [Before Play](#before-play)) |
| security problem | invalid | a settings path outside the package |

Some features are `FULLY_SUPPORTED` or `NOT_REQUIRED` in `src/common/jpt_level_features.c` and never appear. A feature that is
`NOT_SUPPORTED` there is `LIMITED COMPATIBILITY` only when `jpt_level_compat.c` names it, after its effect was checked where it
would take effect; otherwise it blocks the level.

Information never changes the state: a readme, the author's own note (Restart Level does not work), a world without terrain as
the level was made, a scene 23 to 26 read as the game's own, a dependency only mentioned or recommended, heaps and texture pool
sized for the level, and some textures of a world that are nowhere (`MISSING_TEXTURES`): the level plays as in Trespasser CE, which
draws its grey texture for each of them; and a level a trigger loads that neither the package nor the game has
(`MISSING_TRANSITION_LEVEL`): the launcher's row says where the level leads, and when the trigger fires the game stays in the
current level with the notice "The next level is not included in this package". Such lines are logged with `info:`.

A package is analysed in a staging folder first and installed (one rename) when at least one of its levels is `READY` or
`LIMITED COMPATIBILITY`, whatever the source: ZIP, 7z, RAR, Import Folder, Link External Folder or a fan mission of a Trespasser CE
tree. A package with only `INVALID / UNSAFE` levels leaves nothing behind and the page says `Could not import this custom level`,
with Bug Report and Close. A problem of the whole package (an unsafe path, a link, a size limit, encryption, a duplicate) refuses it
whatever its levels are. After an import the page says how many levels need Play Anyway.

Each row shows the level's state in its colour and **Compatibility details**: every reason with its kind, a missing feature apart
from a missing or damaged file and a security problem. The listing record and `manifest.json` (`level_status`: `status`,
`compatibility`, `blockers`, `limitations`) keep each level's state; `runtime.map` has a `compat <scene>|<state>` line per level,
which the game checks.

### Play Anyway

**Play Anyway** shows **Compatibility Warning**: the level's reasons in a list that scrolls, and **Cancel** (the default, also
Escape and a controller's B) or **Play Anyway**. It works with the mouse, the keyboard and a controller, and fits the window at any
DPI. The answer counts for that start alone: nothing is saved, no setting, file or command-line option gives it, and the next start
asks again. Play Anyway never starts an `INVALID / UNSAFE` level.

One confirmation covers the level and the `LIMITED COMPATIBILITY` levels of its package that it leads to, directly or through
other levels: the warning lists their reasons too. A `READY` level that leads to such levels plays with Play and has Play Anyway
as well, to cover them. Before the game starts, the level is analysed again when any of its files changed (a linked folder
included); a level that became `INVALID / UNSAFE` is not started, and one whose reasons changed asks again.

Levels played this way may show graphical issues, broken or missing scripts, gameplay problems or crashes: the port leaves out
what it does not have, and the level was not made for that.

A package installed by an earlier version is analysed again with today's rule (see [Records of v0.1.3](#records-of-v013)); nothing of it
is removed and it is never imported again. The list is ordered by the date of import (newest or oldest first) or by name; a
package of an earlier version takes the date of its oldest file.

The page lists the packages off the UI thread. Its first frame shows `Loading custom levels...` with a spinner, the scan starts
on the next one and the page adopts the result when the job ends (a result asked for before a newer request is dropped). An
import runs on its own worker and shows the launcher's task bar in place of the import buttons: its phase (Reading the package,
Copying the level files, Checking the level files), a percentage that only rises (copying moves with the bytes, a phase without
counts keeps what the one before reached), Cancel, and 100% only when the package is installed. Each package keeps `.runtime\listing.txt`, its listing record, under a key
made of its files (path, size, time), the installed game's files, the analysis version and the engine's limits; while the key
holds, the package is not analysed again. The log has one line per refresh with the counts and times.

### Before Play

When Play or Play Anyway is pressed the level is checked with the runtime's own lookup and admission, and again by the game's
host before every level load (`src/common/jpt_level_gate.c`), while the game is still as it was. A level that fails is not started:
one sentence, Bug Report and Close. Bug Report selects this session's log, where the reasons were just written. The log has the
package, the level, the file, its type, where it was looked for and what it is needed for.

The game does not take the launcher's word alone. At its start it reads each level's state from `runtime.map`: a level without a
recorded state, an `INVALID / UNSAFE` one, or a `LIMITED COMPATIBILITY` one that this launch's Play Anyway does not cover is not
started (`[custom-level] launch blocked: ...`, with a message box on Windows). The same holds at every level load of the session:
a trigger that leads to an `INVALID / UNSAFE` level is refused as unsafe, one that leads to a `LIMITED COMPATIBILITY` level the
confirmation did not cover is refused with "This level needs Play Anyway in the launcher"; the game stays in the current level, as
for any refused transition. A save holds the level it was made in, and is judged the same way when it is loaded, so a save of an
earlier Play Anyway does not open that level in a `READY` start. Restart Level and Quick Load keep the session what it was. The
structural checks below run in every case: a state never replaces them.

| Checked | |
|---|---|
| world | read whole and bounds checked (`src/common/jpt_groff.c`): the engine builds it from these bytes without a look at them |
| terrain data | the file its `TerrainPlacement` names; without it the engine goes on with a null world |
| texture set | each texture by the engine's own key; a missing one is a warning |
| curved bump maps | in the set by the engine's own key: see below |
| engine limits | mesh arrays and their indices, 58 corners a polygon, 16 actions a trigger, 16 elements an expression, 10 submodels of a compound, 10 boxes held by magnets, 32 joints and what they link, substitutes of a skeleton, 64 faces in a point, 64 points of a planted mesh, animated surfaces, 95 characters a name, the memory of its meshes (128 MB) and textures (224 MB), palettes, 260 characters of paths |
| counts of the scene | animals and joints against their sections |
| level name | 19 characters, what the game keeps |

A level that comes without a texture set uses the installed game's of the same name, which may have been made for another build of
the world. Polygons with a curved bump map that such a set lacks would be built from a source that does not exist. In memory, as
the world is read, they are lit flat when their texture has a picture of its own; a texture without one is read as a missing
texture (`src/common/jpt_level_world.c`). The files stay as they are.

### Compatibility report and Bug Report

A level that is not `READY` has its own **Bug Report** button: the compatibility report. It is there for `LIMITED COMPATIBILITY`
and `INVALID / UNSAFE` levels, before any attempt to play them, and after a refused import (the notice's Bug Report). It writes the
level's reasons to this session's log and opens the Bug Report page on it, with its preview, privacy filter and consent: nothing
is sent unless the player sends it, through the same service as any Bug Report.

| In the report | |
|---|---|
| state and reasons | `compatibility=limited (LIMITED COMPATIBILITY)`, each reason with its code, subject, kind and state |
| origin and platform | imported archive, imported folder or external folder (never the folder's path); Windows or Linux |
| versions | the launcher's version, the game version and the operating system, as every Bug Report has them |
| after a run | the `[session]` block (`compatibility=limited experimental=1`, renderer, build), `[custom-level] experimental launch authorized`, the `[level]` lines with the result of each load, and the crash dump when there is one: Bug Report chooses the log of that level's last run |

Scripts, assets, saves and the package's files are never part of it. A log picked by hand stays chosen.

The outcome of an import stays below the import buttons until it is closed or another import starts; the technical side is in
the log.

The log holds the whole import under `custom level import:`: source, size and SHA-256 of the archive, every text of the package
by path, size and SHA-256 (`README` or `TXT`; their words are never copied into the log, and the launcher's **Readme** button
reads them where they are), every file by type, what was ignored or rejected and why, runtime paths, each level with its scene
version, files, what of its format is left out and its compatibility, settings files, dependencies, session settings and the
result (`installed`, `rejected`, with the number of levels in each state). A reason taken from a readme names the readme and the
number of its sentence, never the sentence itself.

Logs written by v0.1.3 copied each readme between `README BEGIN` and `README END` and quoted readme sentences as reasons. Those
logs stay on disk as they are; Bug Report leaves those lines and quotes out of what it previews and sends.

```text
user_data\custom_levels\<package>\
    ...            the package's own files, folders and names, never changed
    manifest.json  what the analysis found (schema_version, source_hash, levels, settings, actions, warnings)
    runtime.map    what the game reads of it: each game path and the package's file that answers it, each level's state
    .runtime\      loading pictures in the game's own format, the world facts and the listing record
```

`manifest.json`, `runtime.map` and `.runtime` are generated. The launcher makes them again when they are missing, damaged or
no longer match the package, which is how a package installed by an earlier version gets them. A manifest of a newer schema
is left alone. Without a `runtime.map` that records the level's state the game does not start it.

### Records of v0.1.3

Packages, links, saves and settings of v0.1.3 are kept as they are; nothing is imported again. Their listing records are of an
older version, so every package is analysed again the first time the page lists it, and its manifest and `runtime.map` are
written anew with each level's state. A level v0.1.3 called `Not supported` becomes `LIMITED COMPATIBILITY` only when that analysis
finds nothing but problems the port can leave out; it is never converted by its old label. The package keeps its name, its date
of import and its saves. A linked folder that is away shows the row its older record describes, and is analysed when it is back.

### Linked folders

**Link External Folder** registers levels where they already are (`launcher/level_link.*`, `LinkLevelFolder` in
`launcher/custom_levels.cpp`). The folder may be one level, a fan mission, a folder of several of them, or a Trespasser CE mod
tree. It is searched as the corpus scanner searches one (8 levels deep, 5,000 folders): a folder with a scene, a `data` folder
with a scene, `fm.ini` or `tp_mod.ini` is a package. Archives in it are not linked (the log counts them): import them.

Each package goes through the checks of an import (unsafe names, links, sizes, the analysis and the `READY` rule) on the files an
import would copy; a package without a `READY` or `LIMITED COMPATIBILITY` level is not linked. A linked package's folder in `user_data` holds only records:

```text
user_data\custom_levels\<package>\
    external.link  the linked folder (UTF-8), the parts of it that are the package, its fan mission, its scenes' identity
    manifest.json  source_type "external"
    runtime.map
    .runtime\
```

The linked folder is only read: no record, cache, guide, loading picture or save is ever written to it, and the game writes
nothing under `data` while a package plays. Its own files named `manifest.json`, `runtime.map`, `external.link` or `.runtime` are
not part of the package. Programs and scripts in it (`.exe`, `.dll`, `.bat`, `.ps1`, `.sh`, ...) are never listed or run.

**Trespasser CE mod trees.** A folder with `tp_mod.ini` whose `FMPath` holds several fan missions becomes one package per fan
mission (a folder that has a scene within 3 levels; `data` and the shared folders are not missions). Each one sees its own folder,
`tp_mod.ini` and the folders `UberModPaths` and `ModPaths` name, never the other missions or the tree's own copy of the game. The
mission plays as the tree's `ActiveFM`, whatever that key says. Files are found in Trespasser CE's order: `UberModPaths`, the
mission (its `data` folder, then its own), `ModPaths`, then the installed game. `fm.ini`, `trespasser.ini` and `tpass.ini` are read
inside the package for its session only, as for an imported one. Nothing has to be moved, renamed or packed.

| Row | |
|---|---|
| External Folder: `<path>` | and ` · <fan mission>` for one of a tree |
| Play, Readme | the files where they are |
| Open Folder | the linked folder |
| Rescan | drops the package's listing record and world cache: the next list reads the folder again |
| Unlink | confirmation; removes the records folder, only when it holds nothing but the launcher's records. The linked folder and the saves stay |
| Folder unavailable | the folder was moved, renamed, or is on a drive that is not connected. The row keeps what was last read, Play is off, **Relocate Folder** and Unlink remain |
| Relocate Folder | the folder's new place, accepted only when it holds the same scenes (by path, any case). The package keeps its name, so its saves stay its own |

Changes made outside the launcher are found without a scan of the whole library: the listing key of a linked package is its
link and its files (path, size, time). A folder that changed is analysed again at the next list, and Play checks the level with the
runtime's own lookup first. When its scenes change, the link's identity follows and the log says that a save of a level that is gone
cannot be loaded. A folder that is the port's own (`user_data`, the game's version folders) or holds it is refused, and so is the
same folder linked again, however its path is spelled (one canonical path, the same file system object).

On Windows the game opens a level's files by ANSI paths of at most 250 characters: a folder whose path the system's code page
cannot spell, or whose deepest file passes that length, is refused with `The game cannot open this folder's path` (Import Folder
works there). Linux takes UTF-8 paths of any length the game's limits allow.

## Analysis

One implementation (`launcher/level_analysis.*`) serves the import, the page and the command line:

```powershell
.\tools\analyze-custom-level.ps1 <ZIP, 7z, RAR or folder> [-Json]
.\tools\analyze-custom-level.ps1 <folder of packages> -All [-Report <folder>] [-Json]
trespasser_recomp.exe --analyze-custom-level <ZIP, 7z, RAR or folder> [--json]
trespasser_recomp.exe --analyze-custom-levels <folder of packages> [--report <folder>] [--json]
```

It installs nothing, opens no window and runs nothing of a package. The second form reads every package below a folder (ZIP, 7z, RAR,
extracted folders, at most 12 levels deep), tells copies apart, and reports for each level its files and where they come from, its
compatibility (`ready`, `limited`, `invalid`: READY, LIMITED COMPATIBILITY, INVALID / UNSAFE), its class (`READY`,
`REJECTED_MISSING`, `REJECTED_UNSUPPORTED`, `REJECTED_MALFORMED`, `REJECTED_OTHER`, the technical reason) and its package's, its
sizes against the 1998 limits and the most frequent problems; with `-Report`, as text and JSON.
`tools/community_level_compatibility.py` groups a corpus by that compatibility; a failed download or extraction stays under
`Not analyzed`, never a state, and a state file of v0.1.3, which has classes alone, keeps its READY and leaves the rest unclassified.

| Layout | Mod folder |
|---|---|
| `loose` | the folder of the scene |
| `data_folder` | the folder that holds `data` |
| `fan_mission` | the folder of `fm.ini`, or the one the readme puts in `mods` |
| `mod_tree` | `ActiveFM` of `tp_mod.ini`, under `FMPath`, beside the file, or the only folder of that name |
| `standalone` | the same, in a package that carries its own copy of the game; that copy is not used |

Files are searched as Trespasser CE searches them: `UberModPaths`, the active mod (its `data` folder, then its own folder),
`ModPaths`, then the installed game. Every layer is a folder of the package; other packages are never seen.

### Scene formats

The game's own scenes are version 22. Trespasser CE writes 23 to 26, and what differs is known section by section from its
loader; a later scene is read as a version 22 one, in memory, when the game opens it (`src/common/jpt_scene.c`). The package's
file stays as it is, saves are the game's own version 22.

| Version | Differs from 22 | |
|---|---|---|
| 23, 24 | nothing the loader reads | |
| 25 | render section 4 (a colour, a mask, optional tables), water block 2 (per-second values), texture swaps of animated meshes | water and meshes converted, the rest left out |
| | AI section: active animals counted instead of 10 places | converted; past 10 they start inactive |
| | CE's own input and action sections | not read by the game's loader |
| | player section, marked: the second stowed object's placement | left out |
| 26 | a script mark after the common part of every object | read past (`src/host/scene_scripts.c`) |
| | CE's script section | not read by the game's loader |

Sizes, counts, offsets and the closing of each section are checked; a scene that does not close is `Unsupported`. A format
version says nothing about what a level needs: dependencies come from the package's own files.

### fm.ini

| Key | |
|---|---|
| `StartLevel` | the package's first level |
| `StreamTPA+=`, `EffectsTPA+=`, `AmbientTPA+=` | samples added to the game's own file; one of the same ID stands for the game's |
| `StreamTPA=` ... | the file stands for the game's own |
| `[level.scn]` | the same keys for one level, and `LoadingImage` (TGA of 16, 24 or 32 bits, any size) |
| `WinMovie=0` | the ending video is skipped |

### Settings

| In the manifest | |
|---|---|
| `mapped` | `EnableDualStow`, `EnhancedSky`, `WaterRefraction`, `MaxActiveAi`: the port's setting, for this session only |
| `built_in` | already so: quick save, no installation check, no opening videos, own saves |
| `recommended` | `ForceMaxObjectDetail`: the player's setting stays |
| `user_choice` | renderer, GPU, resolution, MSAA, VSync, sound device, controls, language, everything in `tpass.ini` |
| `obsolete` | memory sizes, draw distances and debugging of the engine the file was written for |
| `session_limit` | `MeshHeapSize` (40 to 128 MB, raised to what the level's meshes need), `ExtraTerrainNodes` (thousands, up to 300): reserved by the host for this session |
| `required` | `DisableSimpleLevelRestart`, `EnableAiActivityEx` with extended activities and others in `trespasser.ini`, `EndGameDDF`, `MenuTPA`: a feature that is judged by its status |
| `ineffective` | a key that Trespasser CE does not read where it stands |
| `unknown` | any other key |

`fm.ini` goes before `trespasser.ini`. `trespasser.ini`, `trespasser.<name>.ini`, `tpass.ini` and `tp_mod.ini` are read inside
the package and copied nowhere; nothing is saved to the launcher's settings or the registry.

### Readme files

A fixed set of sentence shapes over the package's own file and folder names (`launcher/level_readme.*`); the text is never
run. The destinations are `data`, `data/anim`, `data/menu`, `data/texhw`, `maps`, and "in the mods folder", which names the
mod. A file named twice, a destination that is not one of these or a file that does not fit it moves nothing and is noted
(`readme_not_followed`, with the readme's path and the sentence's number).

## Play

### Minimap and objectives

The launcher writes a guide of every level it can start, `.runtime/guide/<scene>.txt` (`launcher/level_guide.cpp`), after the
package's analysis and before Play when a guide is missing or predates the current objective rules. Its minimap is made from the level's world by the rules that made the
campaign's (`tools/minimap_bounds.py`, `tools/minimap_map.py`; the retail levels come out identical). Ocean floors, invisible
swim limits and collision volumes never become landmarks; a hollow dock, pier, bridge or platform is drawn as its outline, not
as every beam of its mesh. Its objectives follow the level's own triggers as the campaign's do: each hint the level sets leads
to the triggers that set the next one, the last to its exits (`LoadLevel`, `EndGame`); a level that sets no hint has its exit
as its one objective. Location triggers use their authored position. A collision trigger can use its single fixed participant,
such as a keycard reader. An objective without an identifiable position still has a title. A title is the first sentence of
the hint's text in the game's language, else `Objective <n>`.

The campaign's minimap and objectives hold only for a level whose world is the installed game's own (a scene over the game's
`as.grf`, or a level of the game the package leads to). A package's level named as one of the campaign's (`as2.scn`, `be.scn`)
with a world of its own gets its own guide, never the campaign's. Without a guide, or when the world gives no map or no
objective, the minimap shows "No map information" and Show Objective "No objective information". The campaign never reads a
guide.

Once the level is ready, the minimap reads terrain colours from its GRF, PID and SWP or SPZ. Visible terrain layers are
projected from their meshes and composited by their authored `Height` over the WTD base. The minimap uses a separate raster
with the level's world aspect ratio and a maximum side of 2048 pixels. Water, walls and other landmarks come from the
guide. Broad buildings and platforms use projected mesh footprints where available. Objectives beyond the circular minimap's
visible range appear as an arrow on its edge. A package map shown by Show Objective uses that same world position and draws
a hollow marker on the border when it falls outside the picture's bounds.

The raster shows terrain colour before 3D lighting. The geometric land colour covers any guide land without a decoded
terrain layer or base image. Cache keys include the resolved world path, texture resources and guide mask. Raster and guide
updates apply to installed and linked packages on their next load.

### Files

A package is active for one run. The game still asks for `<Data Drive>\data\X` and the package answers first
(`src/common/jpt_custom_level.c`), the original files second. The names in a package may differ from each other
(`MyLevel.scn` with `ML.wtd`) and be in any case; two files told apart only by case answer by their exact name alone.
Files outside `data` (`Map\<level>\x.bmp`, any other folder of the mod) are answered by their path below the game's folder. A
linked package answers from its own folder, limited to the parts its link names, and reads `runtime.map`, loading pictures and
guides from its records in `user_data` (`jpt_custom_level_dir`, `jpt_custom_level_records_dir`); a link that names a path with
`..`, a drive, or a folder that is a link is refused before anything is read. Transitions to the package's other levels and
Restart Level read the same files.

A texture the level's set (`.pid`, `.swp`) lacks is asked for by its path, `Map\<level>\<name>.bmp`; `<level>` is the folder in the
request, from the name of the world, and the game's current directory plays no part. The places are Trespasser CE's
(`jpt_custom_level_texture_try`), each in the package (the mod's folder before its `data` folder, a layer before the next) and
then in the installed game:

1. `texhw\Map\<level>\<name>.bmp`
2. `texhw\Map\<name>.bmp`, shared by every level
3. `Map\<level>\<name>.bmp`

The `texhw` places exist only for a package that has `texhw` files of its own. The first 8 bit uncompressed BMP answers. Names match in
any case, `..` and drives are refused, and another level's folder is never searched. A `.dds`, `.tga` or `.bmp` of `texhw` also takes the
place of a texture of the set where the hardware renderers draw it (`src/common/jpt_texhw.c`, `src/host/texhw_guest.c`): DXT1 to DXT5
and uncompressed pictures with their mips, the texture's own format deciding its alpha. A `.norm.dds`, `.norm.tga` or `.norm.bmp` beside
that picture is its normal map, its alpha the share of the highlight: the polygon is lit per pixel with Trespasser CE's own formula by the
composite of the level's lights (`src/common/jpt_lit.c`), in Direct3D 11 and Vulkan. Meshes with a bump map of the original game are drawn
by the engine itself, so overrides of those are not supported. An override is applied to the textures of the polygons the engine hands to its upload pass (`texhw_tag_polygons`, after `UPLOAD_POLYGONS_VA`), and the game's own writes into a texture's pixels take it away again; a texture drawn by another route keeps the level's own picture. That route is a documented limit of the legacy texture path: an override of such a texture is not used and the level's own texels show. For a texture that is nowhere the game reads Trespasser CE's own stand-in, 4 x 4 and grey, made in memory
(`src/host/missing_textures.c`); no file is written and nothing that exists is hidden by it. The log names each one once, with the
level, the package and every place. Textures of one name are never mixed with the original game's. While a package is active nothing under `data` is written: the
game's own `.asb`, `.gop` and `Map` files are refused.

- Windows: `CreateFileA`, `GetFileAttributesA`, `LZOpenFileA`, `_open`, `fopen` and MSVCIRT's `_sopen` (terrain and
  animation scripts). Level files and paths LZ32 cannot take (128 characters) are read by the host.
- Linux: `jpt_vpath_resolve_read` with an overlay on `C:\data`.
- Sound files: one virtual file per handle (`src/host/stream_vfile.*`, `src/host/tpa_merge.*`); the corrected captions and the
  restored audio stay under the added samples.

Play starts the game as Trespasser CE starts a mod: the package is active before anything of the game is read, and the game opens on
its main menu. Nothing is loaded until the player asks; the scene is never started by the launcher or the host.
Saves and level swap files go to `<saves>\custom_levels\<package>`, for a linked package as for
an imported one (never into its folder), from the main menu on; the game's own settings stay the version's. A scene whose name the game
cannot keep in a save (more than 16 characters, or other than letters, digits, `_` and `-`) is loaded as `LEVELn.SCN`.

| Main menu | In a package's session |
|---|---|
| menu files | the package's `menu` folder answers the game's lookups for the whole session (`mainscreen.ddf`, its pictures, buttons and videos). Each package dialog keeps its own layout and controls. The HD frontend scales supported dialogs proportionally and the game draws unsupported layouts. Numeric textbox labels look up the package's `menu/game_strings.txt` first, then the game's localized menu strings. Dialogs supplied by the game use the campaign's layout adaptations |
| **New Game** | follows Trespasser CE, which reads `fm.ini` at that moment: `StartLevel` is the scene it loads, and `BE.SCN` when there is none, found through the package first, so a mission without a `StartLevel` starts the game's Beach unless it has a `be.scn` of its own; a `StartLevel` may also name a scene of the original game. A package without an `fm.ini` (a loose level or a `data` folder) starts the level chosen in the launcher. `menu/newgame` is played unless `NewGameMovie=0` is set in the `fm.ini` or **Skip Intro** is on; a package's own `menu/newgame.smk` replaces the game's. Only the game's New Game is redirected: Load, Restart Level, a level a trigger loads and Level Select are not. Returning to the main menu and choosing **New Game** again starts it again |
| **Load** | lists and reads the package's saves only; the campaign's and those of other packages are never in the list |
| Level Select (Ctrl+Shift+Q+W, or the package's own Level Select button) | the game's own Direct Load window. It lists every scene of the folders the game searches, as Trespasser CE does: the package's first, then the game's own that the package does not name, without repeats; a scene of another package is never listed. Scenes that the Content Author Requests exclude are not listed |
| **Quit to Main Menu**, the end of the mission | back to the package's main menu, with its files, saves and settings; the session ends only when the game does |

Levels that are `LIMITED COMPATIBILITY` or `INVALID / UNSAFE` are admitted at every load as before ([Before Play](#before-play)), so New Game
and Level Select cannot start what Play would not.

A package's `loader.ddf` takes precedence over the campaign's translated copy. The loading screen uses the scene's
`LoadingImage` or ATX artwork first, then the image named by the layout's `BACKGROUND`, then the package file for
the game's selected loading image. If none can be read, it uses the campaign artwork for that slot. The background fills
the game viewport in fullscreen and windowed modes, keeping its proportions as the viewport changes. Captions and
progress bars scale within the layout independently of the background crop. The engine's missing progress controls are
supplied invisibly in memory.

A package that names its `StartLevel` is one row, which starts it; its other scenes stay installed for the mission's own
transitions. Any other package has a row for each playable level. `Installed levels (N)` counts the rows.

The engine builds each mesh in fixed arrays (2048 polygons, 8192 vertices) without checking them, and community levels go past
them: some have meshes of more than 2048 polygons. A package whose meshes need more gets arrays of that size, up to 8192 polygons
(`src/host/engine_heaps.c`), and one whose loaded meshes need more than the engine's 32 MB, or whose `MeshHeapSize` says so, a larger
heap. `ExtraTerrainNodes` goes to the terrain's tree, the tree of its queries and its scaling arrays as in Trespasser CE. A texture set
beyond the engine's 128 MB pool gets a larger one, up to 256 MB. The buffer that the sections of scenes and saves pass through,
1 MB, has 4 MB in every custom level's session: that of some 130 000 objects. A package that fits asks for none of it and runs with the engine's
own sizes. The log has the limits of the session.

### Trespasser CE and ATX belong to the session

What Trespasser CE and ATX add to the game is never a mode of the port. Each piece is a capability of the running custom level
(`jpt_level_cap_t`, `src/common/jpt_custom_level.h`): the package's content asks for it, and the place where it takes effect asks
`jpt_custom_level_requires`. Nothing is on because the code for it exists.

| Capability | Asked for by |
|---|---|
| `scene_format`, `script_state` | the version of the scenes that are read (23 to 26; 26) |
| `texhw` | `texhw` files in the runtime map |
| `sound_added`, `sound_replaced` | `StreamTPA`, `EffectsTPA`, `AmbientTPA` with `+=`; with `=` |
| `loading_image`, `skip_ending` | `LoadingImage`; `WinMovie=0` |
| `dual_stow`, `water_refraction`, `enhanced_sky`, `active_ai` | the settings of that meaning |
| `mesh_faces`, `mesh_heap_mb`, `terrain_nodes`, `texture_pool_mb` | the size of the content, or `MeshHeapSize` and `ExtraTerrainNodes` |
| `terrain_cull_mm` | `TerrainBackfaceCullBias` above 0 |
| `full_restart`, `sky` | `DisableSimpleLevelRestart` in `trespasser.ini`; a `.sky` file |
| each ActionType from 99 to 121 | the triggers of the package's worlds |

- Without a custom level there are none, and every lookup, setting and limit of this layer answers nothing.
- A session is what started it, not what it loads. One that a package started is custom to its end: the package may use files of the
  original game and lead to its levels, and its capabilities, sounds, textures, settings, limits and saves hold there too. The
  original game's own session, Play in the launcher, is a process without any of this.
- When the session ends (`jpt_custom_level_deactivate`) its files, sounds, settings, limits and what the hosts kept of them
  (`jpt_custom_level_on_end`) are gone; another package starts from none.
- Safeguards are not capabilities: the checks of saves, levels, heaps and allocations, and the grey picture for a texture that is
  nowhere, only keep a load from corrupting memory. Those that end a load or stand in for a file act in a custom level's session alone.

### What a load ends with

| | |
|---|---|
| `BLOCKED_PRECHECK` | refused before the engine is asked: nothing of the game changed |
| `CONTROLLED_LOAD_FAILURE` | ended by the host while loading or playing, before anything was written: `ENGINE_LIMIT_EXCEEDED` (no room) or `ALLOCATION_FAILED` (no memory) |

Every array and heap of the engine counts its elements, asks for their pages (`pvCommitMem`) and only then writes them. The
request is measured against the reservation first (`src/host/engine_heaps.c`); a commit that would leave its own region, a failed
`VirtualAlloc`, `operator new` or `malloc` is caught where the game asks the system (`src/host/alloc_shims.c`, Linux in
`linux_hle.c` and `linux_msvcrt.c`). The session is then ended (`src/host/level_abort.c`): one sentence for the player, the cause in
the log, none of the game's destructors run over what is partly built, and the process ends with it. A scene of more polygons than
the engine holds leaves out the shape without room, as the game does. Outside custom levels nothing of this applies.

Behind each heap of such a session is a guard that is never committed. No known limit reaches it; a write there is a bug of the
port, marked `GUARD_PAGE_HIT` in the fault report.

### Saves

The game's reader trusts every size and count of a save. One whose sections or names do not close, of another version or without
objects is neither listed nor loaded. A save is written to another file and takes the place of the previous one when it is
whole; otherwise the previous one stays and the player is told. In a custom level's session the package and the content of its
worlds are kept behind the save's own data, which the game does not read: a save of another package, or of one whose worlds
changed, is refused (`save incompatible with current custom level`). Saves without that mark, made earlier, are taken. A save of a
`LIMITED COMPATIBILITY` level loads only in a start that Play Anyway covers ([Before Play](#before-play)); the package's saves stay
in its own folder whatever its state.

### Ending and extended AI

`fm.ini`'s `[General] EndGameDDF=<name>` names `menu/<name>.ddf` in the package. The port shows it with the game's own
`CQuitWnd` after the game credits, or after a script calls `TP_Engine.SignalGameCompleted()`; every button,
Space, Return and Escape closes it. A setting a level never uses changes nothing. A missing or malformed DDF is reported
as a configuration warning, leaves the level Limited Compatibility and falls back to the original ending; the package's
menu pictures are only served while its ending is on screen.

The port detects `ActJump = true` and `ActDie = true` on animals in a package's own worlds and enables the corresponding
activities for that package's session. Each animal still reads its own activity flags. ActJump uses the animal's physics
velocity and the obstacle's collision volume to rate a jump, then sends the engine's jump request. ActDie lets a dying
animal vocalize during the game's normal death sequence.

An explicit `[Game] EnableAiActivityEx` in the package's `trespasser.ini` takes precedence. It is read as Trespasser CE reads
it: a 64-bit number, decimal or hexadecimal (`0x...`), `-1` for every bit and `0` for none. Each bit adds one activity to the
brain of every animal of the session; bits not listed here do nothing. Without the setting none of the twelve extended
activities is on.

| Bit | Activity | What the animal does |
|---|---|---|
| 6 | ShoulderCharge | rams its target with the shoulder |
| 8 | VocalOuch | cries out when it is hurt |
| 9 | VocalHelp | calls out when it is afraid |
| 10 | VocalHowl | howls |
| 13 | ActDie | vocalizes while it dies |
| 15 | ActJump | jumps over obstacles |
| 16 | MoveCommandAway | moves away from a target |
| 17 | MoveCommandDontTouch | keeps its distance from a target |
| 19 | MoveCommandStalk | stalks its target |
| 20 | MoveCommandCircle | circles its target |
| 28 | Dash | a burst of speed |
| 30 | LookAt | looks at a target |
| 31 | Taste | tastes a target |
| 35 | BackAway | is weighed against the others and can be chosen, but gives no movement: the class is as empty in Trespasser CE |

The activities are chosen by the game's own brain among the 1998 ones, with their own ratings, and need no new data in saves.

### ActionTypes, skies and menus

The port supports 21 extended trigger actions across IDs 99–121. IDs 107 and 108 are reserved ATX stubs. See [CE and ATX ActionTypes](CE_ATX_ACTIONS.md) for each action's parameters, save behavior and compatibility decisions. Scripted actions (99) use the level's Squirrel VM. Particle rain (119) uses `[RainEffect]` in the package's `ATXconfig.ini` and `MAPS/RNE/default.ini` for the default particle style.

Show Objective (F4 or D-pad Down) displays a map picture selected by action 102. Place the bitmap under the package's `MAPS` folder and use a name relative to that folder. The lookup accepts either slash and ignores case. Video action 105 plays an SMK from the package or the game using the engine's video window.

The hardware renderers draw `.sky` DOME, BODY and STRIP layers with the `OPAQUE`, `ALPHA`, `BURN`, `2X_ALPHA` and `2X_BURN` blend modes. STARS and METEORS layers are unsupported.

Of ATX's `MAPS` folder the port reads what Trespasser CE reads: the map pictures, `LBG/<level>.tga` (or `LBG/default.tga`), the
picture while the level loads, and `LVL/<level>.ini`, the sound files it adds. Animals may name 30 kinds of sounds instead of the 1998
game's 7 (`src/host/ai_vocals.c`), and `RNE/default.ini`, the rain's particles. What ATX has off by default is not asked for: `HUD`, `RAN`,
`NMD`, the texts of its menus. That
a readme requires ATX refuses nothing by itself. A package it says so of is refused for what neither the port nor Trespasser CE has:
`JMP/<level>.ini`, `SPT/<level>.ini`, plugins, and rules of the game changed in its own `ATXconfig.ini`.

Menu files and the videos of the menu folder answer the game while the package is active ([Play](#play)); menu sounds (`MenuTPA`) and
videos that no action or menu plays are kept in a package and not used. `tools/custom-level-compatibility.ps1` prints and
writes the state of a whole folder of packages; it refuses a folder of the development corpus, whose exclusions only
`tools/community_level_compatibility.py` applies ([PROVENANCE](PROVENANCE.md)).

Trespasser CE scripts ([CE_SCRIPTS](CE_SCRIPTS.md)) are read from the `scripts` folder of each game path of the package (its mod
paths, the fan mission, its uber mod paths: CE's load order, the lowest priority first), and judged per level, never per package. A
level needs them when its world names a script class (an object's `Script`, a trigger's action 99 `ScriptAT`) or when a game script, or
a level script for that scene, acts in it; then the analysis lists its classes (`SCRIPT_CLASS`), each file's required script functions
(`SCRIPT_REQUIRES`) and refuses it as `CE_SCRIPT_API` while one of them is not in the port yet: the names the port has are the
registry `src/common/jpt_script_registry.inc`, the same table the VM is checked against. A level that needs none is played
without a VM, beside levels of the same package that need one. A `Script` or `ScriptAT` naming a class that no script declares, or a
game script where an instance script belongs, is noted in the import log and the runtime log (`SCRIPT_UNRESOLVED`), as Trespasser CE does: that object goes without its
script, the VM runs the level's other scripts and the level stays Ready without a warning in the launcher. When a script of the package cannot be read, the class may be
in it (`SCRIPT_UNCONFIRMED`, limited). A class of no CE kind, one made by assignment (`Name <- class ...`), or a needed file that cannot
be read, still leaves the level without a VM (`CE_SCRIPTS`). The runtime map lists the scripts (`nut`) and what the worlds name
(`script`); the game decides again with the same code (`src/common/jpt_script_plan.cpp`). A listing made before a name was added
is judged again: the registry is part of the listing's key.

Restart Level in a custom session restarts the current level whole: the world is purged and the level is loaded again through the
game's own level load, with its loading screen, as when the session entered it. The player, objects, triggers, AI, physics and the actions
of ATX and Trespasser CE start over; the session keeps its package, capabilities, settings and saves. The level is the one the game names
now, so after a transition the second level restarts, and a level of the original game the package leads to restarts as the game's own
files within the same session. The 1998 Restart Level only read the scene again over the world it had, which left a custom level's player
and objects where they were; that is why some readmes say Restart Level does not work. Such a note is information and refuses nothing.
`DisableSimpleLevelRestart` also purges the world before a save of the same level loads. The campaign keeps the game's own Restart Level.

The Readme button opens the original file in the system's own application.

## Content Author Requests

The project respects requests from community content authors not to have their work used in development.

At the author's request, this project does not use their work as development or testing material. The project has therefore chosen to exclude the affected custom-level packages from official support. These packages are marked as Not Supported in the launcher.

Reference: <https://www.trescomforum.org/viewtopic.php?p=150012#p150012>
