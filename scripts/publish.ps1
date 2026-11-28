<#
.SYNOPSIS
  Produces a runnable release build of DKRecorder in one folder: dist\DKRecorder\.

.DESCRIPTION
  Builds the engine (release), publishes the WinUI app self-contained (it needs no .NET or Windows App SDK
  install), and puts dkengine.exe next to DKRecorder.exe, the layout both apps look for first.
  ReadyToRun precompiles the UI for a faster cold start.

.EXAMPLE
  .\scripts\publish.ps1
  .\dist\DKRecorder\DKRecorder.exe
#>
[CmdletBinding()]
param(
    [string] $OutDir
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
if (-not $OutDir) { $OutDir = Join-Path $repo 'dist\DKRecorder' }

# A running copy locks its files.
$running = Get-Process DKRecorder, dkengine -ErrorAction SilentlyContinue |
    Where-Object { $_.Path -and $_.Path.StartsWith($OutDir, [StringComparison]::OrdinalIgnoreCase) }
if ($running) { throw "Close DKRecorder (and its engine, via the tray icon) running from $OutDir first." }

& (Join-Path $PSScriptRoot 'build.ps1') -Config release -Engine
if ($LASTEXITCODE) { throw "Engine build failed." }

if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
dotnet publish (Join-Path $repo 'ui\DKRecorder.UI\DKRecorder.UI.csproj') -c Release -r win-x64 -p:Platform=x64 `
    --self-contained true -p:PublishReadyToRun=true -o $OutDir -nologo -v:minimal
if ($LASTEXITCODE) { throw "UI publish failed (exit code $LASTEXITCODE)." }

Copy-Item (Join-Path $repo 'build\release\engine\dkengine.exe') $OutDir
Copy-Item (Join-Path $repo 'build\release\engine\dkengine.pdb') $OutDir -ErrorAction SilentlyContinue
# FFmpeg ships as replaceable DLLs (LGPL); vcpkg places them next to the engine at build time.
Get-ChildItem (Join-Path $repo 'build\release\engine') -Filter '*.dll' | Copy-Item -Destination $OutDir
Set-Content -Encoding utf8 (Join-Path $OutDir 'THIRD-PARTY-NOTICES.txt') @"
DKRecorder includes third-party software:

- FFmpeg (libavformat, libavcodec, libavutil, libswresample) - LGPL 2.1 or later, dynamically linked.
  Source: https://ffmpeg.org/download.html. You may replace the av*.dll / swresample*.dll files.
- Inter, JetBrains Mono, Geist, Geist Mono fonts - SIL Open Font License 1.1 (see Assets\Fonts\*-OFL.txt).
- nv-codec-headers (NVIDIA Video Codec SDK headers) - MIT.
- spdlog, nlohmann/json, fmt - MIT.
- Windows App SDK, .NET runtime, CommunityToolkit.Mvvm - MIT.
"@

$size = (Get-ChildItem $OutDir -Recurse | Measure-Object Length -Sum).Sum / 1MB
Write-Host ("Published to {0} ({1:N0} MB). Run DKRecorder.exe." -f $OutDir, $size)
