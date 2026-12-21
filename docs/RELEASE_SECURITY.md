# Release security checks

Run these on the final artifacts, after the last package run. Repackaging changes the ZIP hash, so a scan only counts
for the exact file that gets published.

A clean ZIP scan does not cover the programs inside it: an engine can flag an executable in a ZIP that scanned clean.
Scan each file below on its own. Uploads stay manual: no script uploads, publishes or tags anything.

| File | Why |
| --- | --- |
| `JurassicParkTrespasserRecompiled-v<version>-windows-x64.zip` | What Windows players download |
| `JurassicParkTrespasserRecompiled-v<version>-windows-x86.zip` | A copy of the ZIP above, for the 32-bit releases' updater: confirm it has the same SHA-256, so one result covers both |
| `trespasser_recomp.exe`, from the staged folder of that ZIP | The program Windows players run |
| `trg-updater.exe`, from the same staged folder | The helper the launcher starts to update itself |
| `JurassicParkTrespasserRecompiled-v<version>-x86_64.AppImage` | What Linux players download |

The package scripts print the SHA-256 of everything they write: `tools\package-release.ps1` runs both,
`tools\package.ps1` alone prints the ZIP, the program and the helper. Check that each file you upload has the hash
that was printed. The staged folder is
`dist\JurassicParkTrespasserRecompiled-v<version>-windows-x64`. The AppImage is one file: scan it as published.

The program is the native 64-bit (AMD64) host; the releases up to v0.1.6 shipped the 32-bit one. The helper is the separate CLANG64 x64 build of `tools\build-updater.ps1`, static
and with only Windows system DLLs; its debug file stays outside the ZIP. The DLLs beside the program are the Microsoft
Visual C++ runtime, copied unchanged from the Visual Studio redistributable; scan them separately only if an engine
names one.

## How the program is built

- Release is clang-cl + lld-link (`tools\build.ps1 -Config Release`). The host libraries are compiled with ThinLTO
  (`-flto=thin`); the lifted C keeps its per-file code generation. The development build and every test binary stay
  without LTO.
- The PE time stamp is the real link time, as in every earlier release. `/Brepro` is not used: its time stamp is a hash
  of the content, which reads as a false build date.
- No packer, no obfuscation, no encryption of code. Dynamic base, high-entropy ASLR and DEP (`NX_COMPAT`) are on; the
  guest lives in a 4 GB reservation of the host's own, and no guest byte is executed.
- The current folder is not on the DLL search path (`SetDllDirectoryA("")`). No DLL of the disc is loaded: FFmpeg
  decodes the videos and is linked statically.
- In a player build the geometry diagnostic (Ctrl+F12) installs no override and reads no keys: only the tests enable it.

## Self-updater

Publish the ZIP with its `.zip.sha256` file, its `windows-x86` copy with that copy's `.zip.sha256` file, and the
AppImage with its `.AppImage.sha256` file, together, as assets of one
release tagged `v<version>` that is neither a draft nor a prerelease. Installed copies read
`https://api.github.com/repos/saulob/jurassic-park-trespasser-recomp/releases/latest` and offer a version newer than
their own; a release without the ZIP under that exact name, or without a SHA-256 for it, is not offered or not
installed.

What the updater checks before anything in the installation changes:

- Every request and redirect is HTTPS on the default port to `api.github.com`, `github.com`,
  `objects.githubusercontent.com` or `release-assets.githubusercontent.com`, without user information in the address. The
  package and checksum addresses must also start with this repository's `releases/download/` address.
- Transfers stop on a stall, after a total time limit, or when cancelled, and download to a temporary `.part` file in a
  temporary folder outside the installation. A failure removes that folder; a retry downloads again from the start.
- The ZIP must be exactly the published size and match the SHA-256 GitHub reports for the asset, or else the one in the
  published `.zip.sha256` file. A wrong or missing checksum stops the update.
- The ZIP is extracted to the temporary folder and refused if any entry is unsafe (absolute, `..`, links, reserved
  names) or protected: game data (`trespass.exe`, the `game` and `versions` folders, `.tpa`, `.smk`, `.wtd`, `.iso`,
  `.cue` files), user data (`user_data`, saves, `trespasser.ini`, `recomp-registry.txt`, logs, caches) or archives. It
  must hold `trespasser_recomp.exe` and `trg-updater.exe`.

The launcher then closes and `trg-updater.exe`, copied out of the installation, replaces only the files the package
holds, after backing up each one it replaces. Each new file is verified against its staged copy. If any replacement or
the restart of the launcher fails, the backed-up files are restored and the previous launcher is started again; the
helper's log is in the temporary update folder. Nothing outside the package's file list is changed or removed. The
launcher will not start the install while a game started from the same installation is still running.

The AppImage updates itself instead: the downloaded AppImage must have the published size and SHA-256 and be a type 2
AppImage. It is copied next to the installed AppImage file (`$APPIMAGE`, never its read-only mount or a folder under
`/tmp/.mount_*`), given the installed file's mode plus execute permission, verified again, and renamed over it after the
old file is kept as a backup. The same file path is then started with `--launcher`; if it cannot start, the backup is
renamed back. `game`, `user_data` and `logs` next to the AppImage are never touched.

## Release report

Record all values before publishing. v0.1.7, to be filled from the final package run (no scan result of an earlier
release or build applies to these files):

| File | SHA-256 | VirusTotal URL |
| --- | --- | --- |
| Windows ZIP (`windows-x64`) | to be filled | to be filled |
| Windows ZIP copy (`windows-x86`), same SHA-256 as the line above | to be filled | to be filled |
| Linux AppImage | to be filled | to be filled |
| `trespasser_recomp.exe` | to be filled | to be filled |
| `trg-updater.exe` | to be filled | to be filled |

The values for v0.1.6, the files the maintainer checked on VirusTotal and confirmed as passed:

| File | SHA-256 | VirusTotal URL |
| --- | --- | --- |
| Windows ZIP | `7bd0560e35e15d81d35813b4850732953405210cf9eb02d4fc3379a1b5f228d3` | https://www.virustotal.com/gui/file/7bd0560e35e15d81d35813b4850732953405210cf9eb02d4fc3379a1b5f228d3 |
| Linux AppImage | `24fd35d726787e0b6630ed553b054a81a9d47a431b8b13ef5ff05a9a0d50d6e0` | https://www.virustotal.com/gui/file/24fd35d726787e0b6630ed553b054a81a9d47a431b8b13ef5ff05a9a0d50d6e0 |
| `trespasser_recomp.exe` | `defada189a0bf426e828db80eb75acb6f92c48d3c02988ed6dcefdbb3392b00b` | https://www.virustotal.com/gui/file/defada189a0bf426e828db80eb75acb6f92c48d3c02988ed6dcefdbb3392b00b |
| `trg-updater.exe` | `65c2ad96070e8a7952bf6da4ddb79b7f7c43ccd3a87b6d287e6721c4a5ce2472` | https://www.virustotal.com/gui/file/65c2ad96070e8a7952bf6da4ddb79b7f7c43ccd3a87b6d287e6721c4a5ce2472 |

A scan is an additional check, not a guarantee that a file is free of malware.

## Kaspersky report on v0.1.6 (issue #10)

A comment on [#10](https://github.com/saulob/jurassic-park-trespasser-recomp/issues/10) reports that Kaspersky warned, at
start, that the program tried to stop the operating system and security software and to create keys in the security
registry. It is separate from the crash reported in that issue. The report names no detection, component or log, so the
cause is not known and the program is not declared a false positive.

What the sources show, without a runtime trace of the reporter's machine:

- No code of the program, the launcher or the helper writes the Windows registry. The game's own registry calls are
  answered from `user_data\saves\recomp-registry.txt`; a key outside the game's is opened read-only, and creating or
  writing one is refused (`src/host/registry.c` for the 32-bit host, `src/linux/linux_advapi32.c` for the 64-bit one).
- No code shuts down or restarts Windows, changes privileges, or opens another process for anything but reading its
  image name and waiting for it to exit (`launcher/process_probe.cpp`, `launcher/updater/update_platform.cpp`). The only
  process the program ends is its own.
- The 32-bit v0.1.6 program asked Windows for DEP at start (`SetProcessDEPPolicy`) and, where DEP was not effective,
  placed traps at the entries of the recompiled code. The 64-bit program does neither: DEP is always on for it.

Open: the detection name and the Kaspersky report from the reporter, and a check of the v0.1.7 files once built.

## v0.1.6 antivirus investigation

Several builds prepared for v0.1.6 before the final files were scanned (ClamAV locally, VirusTotal by the maintainer),
and some were flagged. None of them was published; the hashes below are superseded and must not be released.

| Build | SHA-256 | Finding |
| --- | --- | --- |
| First ZIP | `c7baf755c8c04d7f75300ed6f0934ac584cbdb5142acaf999ef78997fd59440c` | ClamAV `Win.Trojan.Virut-258`, reported for the ZIP |
| First program | `daf0d6efbe0fc53b61416fa40328853e8851ee35125d2fcab4c453a509bad868` | the same signature, found by ClamAV 1.5.5 run locally on the file |
| First AppImage | `f235aae029e02611fdb36f6833c36bec56e9b98d05ab43f55eb6476aa783b191` | superseded with the rebuilds |
| Second ZIP | `0228ba053787c2864c81bbce729cac2f5fedb56e8d90ebffffa397b0d75d58ea` | no detection |
| Second program | `7f89c6aea0a2311a6f3e1b66d96d8dbbd01d4e302cc94918f29e1737740823bc` | one machine-learning engine (Trapmine, `Malicious.moderate.ml.score`) |
| Third program | `21585c3e287d00b879bcb3bec9b3d824f2ad573bfe48f00977431795d6de4549` | the same machine-learning engine |
| Interim AppImage | `aadcb69e100390495defe01f379ffc9a522bebe6fef5bfc6d98c2262fb057c3d` | superseded by the final AppImage |

- **The signature.** The `Win.Trojan.Virut-258` pattern matched bytes inside the program: the operands of instructions
  that address the recompiled runtime's register globals. The image is fixed at `0x60000000`, so those addresses are
  literal. The earlier releases, whose globals sit at other addresses, were not flagged.
- **What was checked.** The toolchain (the Microsoft-signed Visual Studio, clang-cl and lld-link), the pinned third-party sources and the project's runtime patches, and the Visual C++ runtime
  DLLs, which are identical to the ones of v0.1.5. A clean build in an isolated folder reproduced the program except for
  its link time and the compile date in the Vulkan start-up log line. No defect was found in the sources, the build
  environment or the dependencies.
- **The machine-learning verdict.** Trapmine reports a model score, not a signature, and the earlier program, scanned
  the same way, had none.
- **What changed for the final files.** The geometry diagnostic became inactive in player builds, Release builds use
  ThinLTO ([How the program is built](#how-the-program-is-built)), the game's DLLs load by full path, and the `/Brepro`
  option, which had replaced the PE time stamp by a hash of the content, was removed.
- **What was not done.** Nothing was padded, packed, obfuscated or edited byte by byte, no false-positive report was
  sent to a vendor, and no script uploaded a file.
- The final files above were checked by the maintainer on VirusTotal after the last package run. The effect of each
  change on any single engine is not known, and the change that removed the last finding is not isolated.

## Before publishing

Do not publish while an engine flags any of these files, unless the detection has been investigated to a conclusion
and that conclusion is written down.

Never work around a detection by packing, obfuscating or encrypting the program, by disabling a security product or
by asking players to add an exclusion.
