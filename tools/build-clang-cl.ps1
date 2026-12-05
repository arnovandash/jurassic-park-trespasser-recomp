<#
.SYNOPSIS
  Builds the 32-bit reference host in Release (clang-cl x86 + lld-link). Shorthand for tools\build.ps1 -Arch x86
  -Config Release; the shipped program is the 64-bit one (tools\build.ps1 -Config Release).
.DESCRIPTION
  Forwards to tools\build.ps1 with -Arch x86 -Config Release -Toolchain clang-cl, in build\cmake\clangcl-x86-release.
.PARAMETER Clean
  Deletes the clang-cl build folder first.
.PARAMETER Jobs
  Parallel compile jobs (default: Ninja's choice).
.PARAMETER Run
  Starts the game after a successful build.
.EXAMPLE
  .\tools\build-clang-cl.ps1
  .\tools\build-clang-cl.ps1 -Clean
#>
[CmdletBinding(PositionalBinding = $false)]
param(
    [switch]$Clean,
    [int]$Jobs = 0,
    [switch]$Run
)

$arguments = @{ Arch = 'x86'; Config = 'Release'; Toolchain = 'clang-cl' }
foreach ($name in 'Clean', 'Jobs', 'Run') {
    if ($PSBoundParameters.ContainsKey($name)) { $arguments[$name] = $PSBoundParameters[$name] }
}
& (Join-Path $PSScriptRoot 'build.ps1') @arguments
exit $LASTEXITCODE
