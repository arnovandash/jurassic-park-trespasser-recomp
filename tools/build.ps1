<#
.SYNOPSIS
  Builds trespasser_recomp.exe incrementally (CMake + Ninja). -Run starts the game after a successful build.
.DESCRIPTION
  Reuses what is current and regenerates only what is stale, in this order: the pcrecomp checkout, the lifts (checked
  against lifts\manifest.json), the launcher sources and the CMake configuration. No original game executable is
  looked for, opened or needed: the three lifted builds (lift116 for English and Russian, lift_es117, lift_ptbr117) are
  project artifacts, lifts\<lift>.tar.xz, unpacked by CMake into src\recomp at configuration, and one program,
  trespasser_recomp.exe, carries all of them and runs the one the launcher's game version needs. It is the native
  Windows AMD64 program: the same 64-bit host as Linux, the lifted 32-bit guest in a 4 GB window, built with Visual
  Studio's clang-cl + lld-link in build\cmake\clangcl-x64[-release]. -Arch x86 builds the earlier 32-bit host on
  pcrecomp's native32 runtime, kept as the migration reference (docs\X64_MIGRATION.md).
  Regenerating a lift from an original executable is a maintainer task: tools\generate-lift.ps1.
  Release is the shipped Windows executable. For the x86 reference, development is RelWithDebInfo with MSVC in
  build\cmake\msvc-x86, Release is clang-cl in the MSVC i686 ABI in build\cmake\clangcl-x86-release, and -Toolchain
  msvc keeps an MSVC Release in build\cmake\msvc-x86-release.
  The development default compiles the lifted C with light optimisation; Release with full optimisation.
  Each run writes one log, build\logs\trespasser_recomp_NNN.log (the next free number): the build and, with -Run, the
  game's own output after it and its exit code. The terminal shows progress and problems only.
  A link that fails with LNK1207 on the host's own PDB (left corrupted by an interrupted link) has that PDB and its ILK
  removed and is built once more; the objects and the configuration are kept.
.PARAMETER Run
  After a successful build, starts trespasser_recomp.exe --run and stays attached until it exits. Not started when the
  build fails or when an instance is already running. Saves, settings, downloads and mods of development runs are
  kept in build\user_data (--user_data_root), never in the repository root. The game appends to the run's log (--log-file) and
  always carries --perf-log in this development flow (the performance telemetry; no launcher or packaged run has it); the
  terminal stays concise, and an abnormal exit prints the log's path and its last lines.
.PARAMETER VerboseRuntime
  With -Run, shows the runtime output in the terminal as well (it is always in the log).
.PARAMETER Clean
  Deletes the configuration's build folder first. The game files, lifts\, logs and
  build\user_data are kept.
.PARAMETER Arch
  x64 (default): the native AMD64 program (always clang-cl + lld-link). x86: the 32-bit reference host.
.PARAMETER Config
  RelWithDebInfo (default) or Release.
.PARAMETER Toolchain
  auto (default): clang-cl for x64. For -Arch x86: clang-cl for Release, MSVC for RelWithDebInfo; msvc: MSVC for both
  configurations; clang-cl: the Release toolchain, refused with another -Config.
.PARAMETER GenOpt
  Advanced. Compiler optimisation for the lifted C (it never regenerates it; changing it recompiles all of it).
  Default: what the build folder already uses, else /clang:-O2 for x64, and for x86 /Od for RelWithDebInfo and /O2 for
  Release.
.PARAMETER Trace
  Builds with RECOMP_TRACE (--calltrace, --firsthit, ...). Default: what the build folder already uses.
.PARAMETER BuildDir
  Another build folder, relative to the repository root.
.PARAMETER Jobs
  Parallel compile jobs (default: Ninja's choice).
.PARAMETER GameArgs
  Arguments for trespasser_recomp.exe (with -Run), in order, after --run and --log-file:
  -GameArgs "--renderer","d3d11". Unnamed trailing tokens are collected after them.
.EXAMPLE
  .\tools\build.ps1
  .\tools\build.ps1 -Run
  .\tools\build.ps1 -Config Release
  .\tools\build.ps1 -Config Release -Clean
  .\tools\build.ps1 -Arch x86 -Config Release -Toolchain msvc
  .\tools\build.ps1 -Run -VerboseRuntime
  .\tools\build.ps1 -Run -GameArgs "--renderer","d3d11"
  .\tools\build.ps1 -Run -GameArgs "--watchdog","120"
  .\tools\build.ps1 -GenOpt /O2
  .\tools\build.ps1 -Arch x86
#>
[CmdletBinding(PositionalBinding = $false)]
param(
    [switch]$Run,
    [ValidateSet('x86', 'x64')][string]$Arch = 'x64',
    [switch]$VerboseRuntime,
    [switch]$Clean,
    [ValidateSet('RelWithDebInfo', 'Release')][string]$Config = 'RelWithDebInfo',
    [ValidateSet('auto', 'msvc', 'clang-cl')][string]$Toolchain = 'auto',
    [string]$GenOpt = '',
    [switch]$Trace,
    [string]$BuildDir = '',
    [int]$Jobs = 0,
    [string[]]$GameArgs = @(),
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$LoaderArgs = @()
)

. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_link_recovery.ps1')
$runValue = Resolve-RunValue $Run.IsPresent $PSBoundParameters.ContainsKey('Run') $LoaderArgs
$Run = [bool]$runValue.Run
$LoaderArgs = @($runValue.Remaining)
$root = $script:RepoRoot
$target = Get-Content -LiteralPath (Join-Path $root 'config\target.json') -Raw | ConvertFrom-Json
$pcrecomp = Join-Path $root 'external\pcrecomp'
$hostExitMeaning = @{
    1 = 'setup failed before the game started'
    2 = 'reached a function that is not lifted'
    3 = 'fault in lifted or SelfMod code'
    4 = 'watchdog expired'
    5 = 'indirect jump or call to an address with no lifted entry'
    6 = 'the game reported that it did not finish starting up (WinMain returned 0)'
    7 = 'the game exited with an error code of its own'
    8 = 'the game did not leave its loops within 60 s of a close request'
}

$x64 = $Arch -eq 'x64'
if ($x64 -and $Toolchain -eq 'msvc') { Stop-Tool 'The 64-bit program builds only with clang-cl + lld-link (it uses GNU C extensions); -Toolchain msvc needs -Arch x86.' }
$clangCl = if ($x64 -or $Toolchain -eq 'clang-cl') { $true } elseif ($Toolchain -eq 'msvc') { $false } else { $Config -eq 'Release' }
if (-not $x64 -and $Toolchain -eq 'clang-cl' -and $Config -ne 'Release') {
    Stop-Tool '-Toolchain clang-cl builds only the x86 Release host: use -Config Release.'
}
if (-not $BuildDir) {
    $BuildDir = if ($x64) { if ($Config -eq 'Release') { 'build\cmake\clangcl-x64-release' } else { 'build\cmake\clangcl-x64' } }
                elseif ($clangCl) { 'build\cmake\clangcl-x86-release' } elseif ($Config -eq 'Release') { "build\cmake\msvc-$Arch-release" } else { "build\cmake\msvc-$Arch" }
}
$buildDir = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $root $BuildDir }
$buildDir = [IO.Path]::GetFullPath($buildDir)
[string[]]$hostTargets = @('trespasser_recomp')
$hostExeFolder = if ($x64) { Join-Path $buildDir 'bin' } else { $buildDir }
$hostExe = Join-Path $hostExeFolder "$($hostTargets[0]).exe"

trap { Stop-OnError $_ }

function Get-RunningHost {
    @(Get-Process -Name trespasser_recomp -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -and $_.Path -ieq $hostExe })
}

function Show-Progress([string]$Line) {
    if ($Line -match '^\[(\d+)/(\d+)\]') {
        return ([int]$Matches[1] % 20 -eq 0) -or ($Matches[1] -eq $Matches[2])
    }
    return $Line -match 'error|warning|FAILED|fatal|LNK\d'
}

function Show-PipelineLine([string]$Line) { $Line -notmatch '^\[\*\]\s{3}\d+/\d+' }

# The record tools\fetch_pcrecomp.py writes: the pinned commit, then each patch of patches\pcrecomp\series with its SHA-256.
function Get-PcrecompPatchRecord {
    $dir = Join-Path $root 'patches\pcrecomp'
    $lines = @($target.pcrecomp.commit)
    foreach ($name in (Get-Content -LiteralPath (Join-Path $dir 'series') | ForEach-Object { $_.Trim() } |
            Where-Object { $_ -and -not $_.StartsWith('#') })) {
        $lines += "$(Get-Sha256 (Join-Path $dir $name)) $name"
    }
    return ($lines -join "`n") + "`n"
}

function Get-PcrecompProblem {
    if (-not (Test-Path -LiteralPath (Join-Path $pcrecomp 'runtime\native32\native32.c'))) { return 'not fetched' }
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $head = @(& git -C $pcrecomp rev-parse HEAD 2>$null)
    $code = $LASTEXITCODE
    $ErrorActionPreference = $previous
    if ($code -ne 0 -or "$($head[0])".Trim() -ne $target.pcrecomp.commit) { return "not at the pinned commit $($target.pcrecomp.commit.Substring(0, 7))" }
    $applied = Join-Path $root 'external\pcrecomp.patches'
    if (-not (Test-Path -LiteralPath $applied) -or
        ((Get-Content -LiteralPath $applied -Raw) -replace "`r", '') -ne (Get-PcrecompPatchRecord)) {
        return 'patches\pcrecomp are not applied as listed'
    }
    return $null
}

function Get-PatchFingerprint($Patches) {
    if (-not $Patches -or $Patches.Count -eq 0) { return '' }
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $text = New-Object System.Text.StringBuilder
        foreach ($patch in $Patches) {
            $hex = [System.BitConverter]::ToString($sha.ComputeHash([System.IO.File]::ReadAllBytes($patch.FullName))).Replace('-', '')
            [void]$text.Append($patch.Name).Append(':').Append($hex).Append("`n")
        }
        return [System.BitConverter]::ToString($sha.ComputeHash([System.Text.Encoding]::UTF8.GetBytes($text.ToString()))).Replace('-', '')
    } finally {
        $sha.Dispose()
    }
}

# The launcher's sources (config\launcher_deps.txt): fetched when missing, at another commit or with another patch set
# (launcher\patches\<name>), then patched. The stamp records the commit and the patch fingerprint.
function Sync-LauncherDependencies {
    if (-not (Get-Command git -ErrorAction SilentlyContinue)) { Stop-Tool 'git is needed to fetch the launcher sources (config\launcher_deps.txt).' }
    $fetched = 0
    foreach ($line in Get-Content -LiteralPath (Join-Path $root 'config\launcher_deps.txt')) {
        if ($line -match '^\s*(#|$)') { continue }
        $path, $url, $commit = -split $line
        $dir = Join-Path $root $path
        $stamp = Join-Path $dir '.jpt_commit'
        $patches = @(Get-ChildItem -LiteralPath (Join-Path $root ('launcher\patches\' + (Split-Path $path -Leaf))) -Filter '*.patch' -File -ErrorAction SilentlyContinue | Sort-Object Name)
        $fingerprint = Get-PatchFingerprint $patches
        $expected = if ($fingerprint) { "$commit`n$fingerprint" } else { $commit }
        if ((Test-Path -LiteralPath $stamp) -and (Get-Content -LiteralPath $stamp -Raw).Trim() -eq $expected) { continue }
        Write-Step "Fetching $path ($($commit.Substring(0, 7)))"
        if (Test-Path -LiteralPath $dir) { Remove-Item -LiteralPath $dir -Recurse -Force }
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        & git -C $dir init --quiet
        & git -C $dir fetch --quiet --depth 1 $url $commit
        if ($LASTEXITCODE -ne 0) { Stop-Tool "git fetch failed for $url" }
        & git -C $dir -c advice.detachedHead=false checkout --quiet FETCH_HEAD
        foreach ($patch in $patches) {
            & git -C $dir apply $patch.FullName
            if ($LASTEXITCODE -ne 0) { Stop-Tool "patch $($patch.Name) does not apply to $path" }
        }
        [System.IO.File]::WriteAllText($stamp, $expected, [System.Text.Encoding]::ASCII)
        $fetched++
    }
    if ($fetched -eq 0) { Write-Step 'Launcher sources: current' }
}

function Get-CmakeProblem([string]$GenOptWanted, [string]$TraceWanted, [bool]$ClangCl) {
    $cache = Join-Path $buildDir 'CMakeCache.txt'
    if (-not ((Test-Path -LiteralPath (Join-Path $buildDir 'build.ninja')) -and (Test-Path -LiteralPath $cache))) { return 'not configured' }
    $sourceDir = Get-CmakeCacheValue $cache 'CMAKE_HOME_DIRECTORY'
    if (-not $sourceDir -or ([IO.Path]::GetFullPath($sourceDir) -ne $root)) { return 'configured for another source folder' }
    if ((Get-CmakeCacheValue $cache 'CMAKE_BUILD_TYPE') -ne $Config) { return 'another configuration' }
    $compiler = [IO.Path]::GetFileName("$(Get-CmakeCacheValue $cache 'CMAKE_CXX_COMPILER')")
    $linker = [IO.Path]::GetFileName("$(Get-CmakeCacheValue $cache 'CMAKE_LINKER')")
    $compilerTarget = "$(Get-CmakeCacheValue $cache 'CMAKE_CXX_COMPILER_TARGET')"
    if ($ClangCl) {
        if ($compiler -notmatch '^clang-cl(\.exe)?$' -or $linker -notmatch '^lld-link(\.exe)?$' -or
            $compilerTarget -ne $(if ($x64) { '' } else { 'i686-pc-windows-msvc' })) { return 'another toolchain' }
    } elseif ($compiler -notmatch '^cl(\.exe)?$') {
        return 'another toolchain'
    }
    if ($x64) {
        if ((Get-CmakeCacheValue $cache 'JPT_LINUX_GEN_OPT') -ne $GenOptWanted) { return 'another -GenOpt' }
        if ("$(Get-CmakeCacheValue $cache 'FFMPEG_ROOT')" -ne "$ffmpegRoot") { return 'another FFmpeg' }
    } else {
        if ((Get-CmakeCacheValue $cache 'TRESPASSER_GEN_OPT') -ne $GenOptWanted) { return 'another -GenOpt' }
        if ((Get-CmakeCacheValue $cache 'TRESPASSER_TRACE') -ne $TraceWanted) { return 'another -Trace' }
    }
    if ("$(Get-CmakeCacheValue $cache 'CMAKE_COMMAND')".Replace('/', '\') -ne (Get-Command cmake.exe).Source) { return 'configured by another CMake' }
    return $null
}

Open-RunLog
Write-Host "Log: $($script:RunLogPath)"
Add-RunLog "command: tools\build.ps1 $(@($PSBoundParameters.GetEnumerator() | ForEach-Object { "-$($_.Key) $($_.Value -join ' ')" }) -join ' ')"
Add-RunLog "repository $root, build folder $buildDir, configuration $Config, toolchain $(if ($clangCl) { 'clang-cl' } else { 'msvc' })"

$running = @(Get-RunningHost)
if ($running.Count -gt 0) {
    Write-Warn "trespasser_recomp.exe is already running (PID $($running.Id -join ', ')); it cannot be rebuilt or started again."
    Write-Warn 'Close it and run this script again.'
    Close-RunLog
    if ($Run) { return }
    exit 1
}

if ($Clean) {
    $buildRoot = [IO.Path]::GetFullPath((Join-Path $root 'build')) + '\'
    if (-not $buildDir.StartsWith($buildRoot, [StringComparison]::OrdinalIgnoreCase)) {
        Stop-Tool "-Clean only removes folders under $buildRoot; $buildDir is outside it."
    }
    if (Test-Path -LiteralPath $buildDir) {
        Write-Step "Cleaning $buildDir"
        Remove-Item -LiteralPath $buildDir -Recurse -Force
    }
}

$msvc = Enter-Msvc $Arch
if ($clangCl) {
    $llvm = Join-Path $env:VSINSTALLDIR 'VC\Tools\Llvm\x64\bin'
    foreach ($tool in 'clang-cl.exe', 'lld-link.exe', 'llvm-lib.exe', 'llvm-mt.exe') {
        if (-not (Test-Path -LiteralPath (Join-Path $llvm $tool))) {
            Stop-Tool "Missing $(Join-Path $llvm $tool): install the 'C++ Clang tools for Windows' component of Visual Studio."
        }
    }
    $env:PATH = "$llvm;$env:PATH"
    Write-Step "Toolchain clang-cl $Arch + lld-link ($((& clang-cl --version | Select-Object -First 1))), $Config"
} else {
    Write-Step "Toolchain MSVC $Arch ($msvc), $Config"
}

$ffmpegRoot = $null
if ($x64) {
    Write-Step 'FFmpeg for the videos: pinned, LGPL-only, Smacker only (tools/ffmpeg-bootstrap.sh, built once into build\deps\ffmpeg)'
    $ffmpegRoot = Sync-FFmpegX64 $Jobs
    if (-not $ffmpegRoot) { Write-Warn "No FFmpeg: $script:FFmpegProblem. This build skips the game's videos." }
}

$problem = Get-PcrecompProblem
if ($problem) {
    Write-Step "Fetching pcrecomp: $problem"
    Assert-PythonModules @('json')
    if ((Invoke-Python 'tools\fetch_pcrecomp.py' @() { param($l) Show-PipelineLine $l }) -ne 0) { Stop-Tool 'pcrecomp fetch failed' }
} else {
    Write-Step 'pcrecomp: current'
}

if ((Invoke-Python 'tools\lifts.py' @('verify')) -ne 0) {
    Show-LogTail
    Stop-Tool 'The lifts do not match lifts\manifest.json: restore lifts\ from the source tree (maintainers regenerate them with tools\generate-lift.ps1).'
}
Write-Step 'Lifts: lifts\manifest.json matches lifts\*.tar.xz (CMake unpacks them)'

Sync-LauncherDependencies

$cache = Join-Path $buildDir 'CMakeCache.txt'
$cached = Test-Path -LiteralPath $cache
$genOptVariable = if ($x64) { 'JPT_LINUX_GEN_OPT' } else { 'TRESPASSER_GEN_OPT' }
$defaultGenOpt = if ($x64) { '/clang:-O2' } elseif ($Config -eq 'Release') { '/O2' } else { '/Od' }
$cachedGenOpt = if ($cached) { Get-CmakeCacheValue $cache $genOptVariable } else { $null }
# A folder still on the former x64 default follows the new one (cmake/JptLinux.cmake, JPT_LINUX_GEN_OPT_POLICY).
if ($x64 -and $cachedGenOpt -eq '/clang:-O1' -and (Get-CmakeCacheValue $cache 'JPT_LINUX_GEN_OPT_POLICY') -ne '2') { $cachedGenOpt = $null }
$genOptWanted = if ($GenOpt) { $GenOpt } elseif ($cachedGenOpt) { $cachedGenOpt } else { $defaultGenOpt }
$traceOn = if ($PSBoundParameters.ContainsKey('Trace')) { $Trace.IsPresent } else { $cached -and ((Get-CmakeCacheValue $cache 'TRESPASSER_TRACE') -eq 'ON') }
$traceWanted = if ($traceOn) { 'ON' } else { 'OFF' }

$problem = Get-CmakeProblem $genOptWanted $traceWanted $clangCl
if ($problem -eq 'another toolchain') {
    Stop-Tool "$buildDir was configured with another compiler: run with -Clean (it removes only that build folder) or choose the matching -Toolchain."
}
if ($problem) {
    Write-Step "Configuring CMake: $problem"
    $configureArgs = @('-S', $root, '-B', $buildDir, '-G', 'Ninja', "-DCMAKE_BUILD_TYPE=$Config")
    if ($x64) {
        $configureArgs += @('-DCMAKE_C_COMPILER=clang-cl', '-DCMAKE_CXX_COMPILER=clang-cl', '-DCMAKE_LINKER=lld-link', "-DJPT_LINUX_GEN_OPT=$genOptWanted",
            '-DJPT_LINUX_GEN_OPT_POLICY=2', '-UJPT_FFMPEG_*', $(if ($ffmpegRoot) { "-DFFMPEG_ROOT=$ffmpegRoot" } else { '-UFFMPEG_ROOT' }))
    } else {
        if ($clangCl) {
            $configureArgs += @('-DCMAKE_C_COMPILER=clang-cl', '-DCMAKE_CXX_COMPILER=clang-cl',
                '-DCMAKE_C_COMPILER_TARGET=i686-pc-windows-msvc', '-DCMAKE_CXX_COMPILER_TARGET=i686-pc-windows-msvc')
        } else {
            $configureArgs += @('-DCMAKE_C_COMPILER=cl', '-DCMAKE_CXX_COMPILER=cl')
        }
        $configureArgs += @("-DTRESPASSER_GEN_OPT=$genOptWanted", "-DTRESPASSER_TRACE=$traceWanted")
    }
    if ((Invoke-Logged 'cmake' $configureArgs { param($l) $l -match 'error|warning|CMake Error' }) -ne 0) {
        Show-LogTail
        Stop-Tool 'CMake configuration failed'
    }
}

Write-Step 'Building incrementally (the first build compiles about 1.5 million lines of C and takes a while)'
$ninjaArgs = @('-C', $buildDir)
if ($Jobs -gt 0) { $ninjaArgs += @('-j', $Jobs) }
$ninjaArgs += $hostTargets
$ninja = {
    $lines = [System.Collections.Generic.List[string]]::new()
    $code = Invoke-Logged 'ninja' $ninjaArgs { param($l) Show-Progress $l } $lines
    @{ Code = $code; Lines = $lines.ToArray() }
}
$buildCode = Invoke-BuildWithLinkRecovery $ninja $buildDir $hostTargets
if ($buildCode -ne 0) {
    Show-LogTail
    Stop-Tool 'Build failed' $buildCode
}
if (-not (Test-Path -LiteralPath $hostExe)) { Stop-Tool "Missing $hostExe" }
Write-Host ''
Write-Host "Built $hostExe" -ForegroundColor Green
Add-RunLog "built $hostExe"
if (-not $Run) {
    Close-RunLog
    Write-Host "Log: $($script:RunLogPath)"
    return
}

# One log per run: the game appends to this one, so options that would make it open another are dropped.
$forwarded = @()
$LoaderArgs = @($GameArgs) + @($LoaderArgs)
for ($i = 0; $i -lt $LoaderArgs.Count; $i++) {
    if ($LoaderArgs[$i] -eq '--') {
        $forwarded += $LoaderArgs[$i..($LoaderArgs.Count - 1)]
        break
    }
    if ($LoaderArgs[$i] -in @('--log-dir', '--log-file')) {
        Write-Warn "$($LoaderArgs[$i]) ignored: this run logs to $($script:RunLogPath)"
        $i++
        continue
    }
    $forwarded += $LoaderArgs[$i]
}
if ($forwarded -notcontains '--user_data_root' -and -not ($forwarded | Where-Object { $_ -like '--user_data_root=*' })) {
    $forwarded = @('--user_data_root', (Join-Path $root 'build\user_data')) + $forwarded
}
# A Release program looks for game\ next to itself; development runs use the repository's.
if ($forwarded -notcontains '--game' -and -not $env:TRESPASSER_GAME_DIR) {
    $forwarded = @('--game', (Join-Path $root 'game')) + $forwarded
}
# The development run always carries the performance telemetry; it is not part of any packaged launch.
if ($forwarded -notcontains '--perf-log') { $forwarded = @('--perf-log') + $forwarded }
$runArguments = @('--run', '--log-file', $script:RunLogPath) + $forwarded
# Paths checked headless that still need sessions in the game before they become the default: on in this development run
# only, in this process's environment. A variable already set (0 turns a path off) is left as it is.
$developmentPaths = [ordered]@{ JPT_GPU_SHADE = '1'; JPT_REPLAY_THREAD = '1' }
$developmentSet = @($developmentPaths.Keys | Where-Object { -not [Environment]::GetEnvironmentVariable($_) })
$quiet = -not $VerboseRuntime
$code = $null
$startError = $null

Write-Step 'Starting trespasser_recomp.exe --run'
if ($quiet) { Write-Host 'Run output goes to the log only; -VerboseRuntime shows it here.' }
$quotedArguments = @($runArguments | ForEach-Object {
    if ($_ -eq '' -or $_ -match '[\s"]') { '"' + ($_ -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"' } else { $_ }
})
foreach ($name in $developmentSet) { [Environment]::SetEnvironmentVariable($name, $developmentPaths[$name]) }
$pathStates = ($developmentPaths.Keys | ForEach-Object { "$_=$([Environment]::GetEnvironmentVariable($_))" }) -join ', '
Add-RunLog "development paths for this run: $pathStates"
Write-Host "Development paths for this run: $pathStates"
Add-RunLog "> $hostExe $($quotedArguments -join ' ')"
Add-RunLog '--- trespasser_recomp.exe appends to this file from here until it exits ---'
Suspend-RunLog
Push-Location $root
try {
    if ($quiet) {
        # The host echoes its log to the stderr it inherits; NUL keeps that out of the terminal.
        # Start-Process rejects the same string for both redirections, so stderr uses the device path form of NUL.
        $process = Start-Process -FilePath $hostExe -ArgumentList $quotedArguments -NoNewWindow -PassThru `
            -RedirectStandardOutput 'NUL' -RedirectStandardError '\\.\NUL'
        $null = $process.Handle # keeps the exit code readable after the process ends
        $process.WaitForExit()
        $code = $process.ExitCode
    } else {
        & $hostExe @runArguments
        $code = $LASTEXITCODE
    }
}
catch { $startError = $_ }
finally {
    foreach ($name in $developmentSet) { [Environment]::SetEnvironmentVariable($name, $null) }
    Pop-Location
    Resume-RunLog
}

if ($startError) {
    Add-RunLog "trespasser_recomp.exe could not be started: $($startError.Exception.Message)"
    Close-RunLog
    Write-Host "error: trespasser_recomp.exe could not be started: $($startError.Exception.Message)" -ForegroundColor Red
    Write-Host "Log: $($script:RunLogPath)"
    exit 1
}
$meaning = if ($code -eq 0) { 'normal exit' } elseif ($hostExitMeaning.ContainsKey($code)) { $hostExitMeaning[$code] } else { 'abnormal exit' }
Add-RunLog "--- trespasser_recomp.exe exited with code $code ($meaning) ---"
Close-RunLog
Write-Host "trespasser_recomp.exe exit code $code"
Write-Host "Log: $($script:RunLogPath)"
if ($code -ne 0) {
    Write-Warn "Exit ${code}: $meaning."
    if ($quiet) { Show-LogTail 30 }
}
exit $code
