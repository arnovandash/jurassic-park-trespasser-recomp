# Profile-guided optimisation of the x64 build (clang-cl): instrumented build, merge of the raw profiles, optimised build.
# This script builds nothing and starts nothing: -Step Commands prints the steps, -Step Merge merges profiles you collected.
#   .\tools\pgo.ps1 -Step Commands
#   .\tools\pgo.ps1 -Step Merge -ProfileDir <folder with *.profraw> -Output pgo\trespasser.profdata
param(
    [ValidateSet('Commands', 'Merge')][string]$Step = 'Commands',
    [string]$ProfileDir = '',
    [string]$Output = 'pgo\trespasser.profdata'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

if ($Step -eq 'Commands') {
    @"
1. Instrumented build in its own folder (host and lifted code with -fprofile-instr-generate):
     cmake -S . -B build\cmake\clangcl-x64-pgo -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link -DJPT_PGO=generate
     ninja -C build\cmake\clangcl-x64-pgo trespasser_recomp
2. Play the usual scenarios with the instrumented game (menu, loading, a long outdoor run, water, dinosaurs, a save/load), with
     `$env:LLVM_PROFILE_FILE = '<folder>\trespasser-%p-%m.profraw'` set before starting it; exit the game normally.
3. Merge:
     .\tools\pgo.ps1 -Step Merge -ProfileDir <folder> -Output pgo\trespasser.profdata
4. Optimised build, another folder:
     cmake -S . -B build\cmake\clangcl-x64-pgo-use -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link -DJPT_PGO=use -DJPT_PGO_PROFILE=<full path of the .profdata>
     ninja -C build\cmake\clangcl-x64-pgo-use trespasser_recomp
Both configure lines need the remaining arguments tools\build.ps1 passes for its x64 configure (-DJPT_LINUX_GEN_OPT=..., -DJPT_LINUX_GEN_OPT_POLICY=2, FFmpeg root) so the lifted code is\r\ncompiled the same way as the default build.
Compare it with the default build (frame times, P95/P99) before keeping it; -DJPT_LIFTED_LTO=ON adds ThinLTO to the lifted sources.
"@
    return
}

if (-not $ProfileDir -or -not (Test-Path -LiteralPath $ProfileDir -PathType Container)) { throw "ProfileDir '$ProfileDir' is not a folder" }
$raw = @(Get-ChildItem -LiteralPath $ProfileDir -Filter '*.profraw' -File)
if ($raw.Count -eq 0) { throw "no .profraw files in $ProfileDir" }
$profdata = Get-Command llvm-profdata -ErrorAction SilentlyContinue
if (-not $profdata) { throw 'llvm-profdata is not on PATH (Visual Studio\VC\Tools\Llvm\x64\bin)' }
$out = if ([IO.Path]::IsPathRooted($Output)) { $Output } else { Join-Path $root $Output }
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $out) | Out-Null
& $profdata.Source merge -o $out ($raw | ForEach-Object FullName)
if ($LASTEXITCODE -ne 0) { throw "llvm-profdata failed with $LASTEXITCODE" }
"merged $($raw.Count) profile(s) into $out"
