<#
.SYNOPSIS
  Builds DKRecorder: the C++ engine (CMake + vcpkg + MSVC) and the WinUI shell (dotnet).

.EXAMPLE
  .\scripts\build.ps1                 # debug engine + UI
  .\scripts\build.ps1 -Test           # also run engine unit tests
  .\scripts\build.ps1 -Config release -Engine
#>
[CmdletBinding()]
param(
    [ValidateSet('debug', 'release')] [string] $Config = 'debug',
    [switch] $Engine,
    [switch] $Ui,
    [switch] $Test,
    # Configure only (installs vcpkg dependencies) without compiling.
    [switch] $ConfigureOnly
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$buildEngine = $Engine -or -not $Ui
$buildUi = $Ui -or -not $Engine

function Invoke-Native {
    param([string] $What, [scriptblock] $Command)
    & $Command
    if ($LASTEXITCODE -ne 0) { throw "$What failed (exit code $LASTEXITCODE)" }
}

if ($buildEngine) {
    # Resolve vcpkg before entering the VS dev shell: VS 2022/2026 set VCPKG_ROOT to their bundled copy,
    # which lacks our overlay triplets and pinned ports.
    $vcpkgRoot = if ($env:DK_VCPKG_ROOT) { $env:DK_VCPKG_ROOT } elseif ($env:VCPKG_ROOT -and $env:VCPKG_ROOT -notmatch 'Microsoft Visual Studio') { $env:VCPKG_ROOT } else { 'C:\dev\vcpkg' }
    if (-not (Test-Path (Join-Path $vcpkgRoot 'vcpkg.exe'))) {
        throw "vcpkg not found at $vcpkgRoot. Clone and bootstrap it (see README)."
    }

    # Enter the MSVC x64 developer environment if cl.exe isn't already on PATH.
    if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
        if (-not (Test-Path $vswhere)) { throw "Visual Studio Build Tools not installed (see README)." }
        $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if (-not $vs) { throw "MSVC x64 tools not found. Install the 'Desktop development with C++' workload." }
        # VsDevCmd's helper scripts call vswhere by name.
        $env:PATH = "$(Split-Path $vswhere);$env:PATH"
        Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
        Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    }
    $env:VCPKG_ROOT = $vcpkgRoot

    Push-Location $repo
    try {
        Invoke-Native 'CMake configure' { cmake --preset $Config }
        if ($ConfigureOnly) { return }
        Invoke-Native 'CMake build' { cmake --build --preset $Config }
        if ($Test) {
            Invoke-Native 'Engine tests' { ctest --preset $Config }
        }
    } finally {
        Pop-Location
    }
}

if ($buildUi) {
    if (-not (Get-Command dotnet -ErrorAction SilentlyContinue) -or -not (& dotnet --list-sdks)) {
        throw ".NET SDK not installed. Run: winget install --id Microsoft.DotNet.SDK.10"
    }
    $dotnetConfig = if ($Config -eq 'release') { 'Release' } else { 'Debug' }
    Invoke-Native 'UI build' {
        dotnet build (Join-Path $repo 'ui\DKRecorder.UI\DKRecorder.UI.csproj') -c $dotnetConfig -p:Platform=x64
    }
}

Write-Host "Build complete ($Config)."
