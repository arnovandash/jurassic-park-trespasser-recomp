# What a release needs that is not in Git: the reviewed AppImage runtime, kept in cache\ (ignored, never mirrored or
# packaged), and the check that the shared WSL2 distribution UbuntuBuild exists. Dot-sourced by tools\package-release.ps1.

$script:DefaultWslDistro = 'UbuntuBuild'

function Get-PinnedRuntimeSha256([string]$Root) {
    $baseline = Get-Content -LiteralPath (Join-Path $Root 'patches\appimage-runtime\baseline.env') -Raw
    if ($baseline -notmatch '(?m)^RUNTIME_SHA256=([0-9a-f]{64})\s*$') { throw 'RUNTIME_SHA256 not found in patches\appimage-runtime\baseline.env' }
    return $Matches[1]
}

function Test-FileSha256([string]$File, [string]$Sha256) {
    try {
        (Test-Path -LiteralPath $File -PathType Leaf) -and (Get-FileHash -LiteralPath $File -Algorithm SHA256).Hash.ToLowerInvariant() -eq $Sha256
    } catch { $false }
}

# cache\appimage-runtime\runtime-x86_64 when it has the pinned SHA-256. Otherwise $Import is asked to place a copy there
# (from the UbuntuBuild runtime store); a file with any other hash is deleted and $null returned, so nothing unreviewed is used.
function Resolve-ReviewedRuntime([string]$Root, [scriptblock]$Import) {
    $sha256 = Get-PinnedRuntimeSha256 $Root
    $file = Join-Path $Root 'cache\appimage-runtime\runtime-x86_64'
    if (Test-FileSha256 $file $sha256) { return $file }
    Remove-Item -LiteralPath $file -ErrorAction SilentlyContinue
    if ($Import) {
        New-Item -ItemType Directory -Force (Split-Path $file -Parent) | Out-Null
        & $Import $file $sha256
        if (Test-FileSha256 $file $sha256) { return $file }
        Remove-Item -LiteralPath $file -ErrorAction SilentlyContinue
    }
    return $null
}

function Get-WslDistroNames {
    @(& wsl.exe -l -q 2>$null | ForEach-Object { ($_ -replace "`0", '').Trim() } | Where-Object { $_ })
}

# Makes sure the shared distribution exists and answers. This project neither imports nor creates a distribution and
# installs nothing in it: UbuntuBuild is provisioned once for all projects. Sets $script:RepoWsl, the checkout's path in
# the distribution. Returns a problem or $null.
function Initialize-WslBuildEnvironment([string]$Root, [string]$Name) {
    if ((Get-WslDistroNames) -notcontains $Name) {
        return "WSL distribution $Name does not exist. $script:DefaultWslDistro is provisioned once for all projects (ubuntu-build/docs/MIGRATION.md; check it with ub-doctor); this project does not import or create a distribution."
    }
    $probe = & wsl.exe -d $Name --exec /bin/uname -sm 2>&1
    if ($LASTEXITCODE -ne 0 -or "$probe" -notmatch 'Linux x86_64') {
        return "WSL distribution $Name is not usable ($(("$probe" -replace '\0', '').Trim())). $script:DefaultWslDistro is provisioned once for all projects (ubuntu-build/docs/MIGRATION.md; check it with ub-doctor)."
    }
    $RepoWsl = (& wsl.exe -d $Name --exec /usr/bin/wslpath -a -u $Root | Out-String).Trim()
    if ($LASTEXITCODE -ne 0 -or -not $RepoWsl) { return 'wslpath could not convert the repository path.' }
    $script:RepoWsl = $RepoWsl
    return $null
}
