<#
.SYNOPSIS
  Measures a recorder's in-game cost with PresentMon.

.DESCRIPTION
  Runs a game (by default tools/stressgame) for several timed passes and captures:
    - per-frame data with PresentMon (frame time, GPU busy, present mode);
    - the recorder process's CPU and RAM, when -RecorderProcess is given.
  Results go to bench/results/<Condition>/. Then run summarize.ps1 to compare conditions.

  Typical session (same game settings each time):
    .\bench\run.ps1 -Condition baseline
    .\bench\run.ps1 -Condition obs-nvenc     -RecorderProcess obs64      # start OBS recording first
    .\bench\run.ps1 -Condition dk-quality    -RecorderProcess dkengine
    .\bench\run.ps1 -Condition dk-lowimpact  -RecorderProcess dkengine
    .\bench\summarize.ps1

  PresentMon needs an elevated terminal, or your account in the "Performance Log Users" group.

.PARAMETER Condition
  Label for this configuration, e.g. baseline, obs-nvenc, dk-quality.
.PARAMETER Game
  Game executable to launch. Defaults to the stressgame build. Use -ExternalGame to measure a game you start yourself.
.PARAMETER ProcessName
  Process name PresentMon should track, defaults to the -Game file name.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [ValidatePattern('^[\w.-]+$')] [string] $Condition,
    [string] $Game,
    [string] $ProcessName,
    # Load 1024 keeps an RTX 2070 99% busy (about 260 fps at 720p, about 120 fps at 1080p), like a real game.
    # Lighter loads end up bound by present and copy overhead instead.
    [string[]] $GameArgs = @('--borderless', '--load', '1024'),
    [switch] $ExternalGame,
    [string] $RecorderProcess,
    [ValidateRange(5, 3600)] [int] $Seconds = 60,
    [ValidateRange(0, 600)] [int] $Warmup = 10,
    [ValidateRange(1, 20)] [int] $Runs = 3,
    [string] $PresentMon
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot

function Resolve-PresentMon {
    param([string] $Hint)
    if ($Hint) { return (Resolve-Path $Hint).Path }
    foreach ($name in 'presentmon', 'PresentMon', 'PresentMon-x64') {
        $cmd = Get-Command $name -ErrorAction SilentlyContinue
        if ($cmd) { return $cmd.Source }
    }
    $found = Get-ChildItem -Path "$env:ProgramFiles\Intel", "$env:LOCALAPPDATA\Microsoft\WinGet\Packages" `
        -Filter 'PresentMon*.exe' -Recurse -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -notmatch 'Service|Capture' } | Select-Object -First 1
    if ($found) { return $found.FullName }
    throw "PresentMon not found. Install it with: winget install --id Intel.PresentMon.Console"
}

function Test-CanTrace {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = [Security.Principal.WindowsPrincipal]::new($identity)
    if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { return $true }
    # S-1-5-32-559 = Performance Log Users
    return [bool]($identity.Groups | Where-Object { $_.Value -eq 'S-1-5-32-559' })
}

if (-not $ExternalGame -and -not $Game) {
    $candidates = 'build\release\tools\stressgame\stressgame.exe', 'build\debug\tools\stressgame\stressgame.exe'
    $Game = $candidates | ForEach-Object { Join-Path $repo $_ } | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $Game) { throw "stressgame.exe not built. Run .\scripts\build.ps1 -Config release first." }
}
if (-not $ProcessName) {
    if (-not $Game) { throw "-ProcessName is required with -ExternalGame." }
    $ProcessName = Split-Path -Leaf $Game
}
if (-not $ProcessName.EndsWith('.exe')) { $ProcessName += '.exe' }

$pm = Resolve-PresentMon $PresentMon
if (-not (Test-CanTrace)) {
    Write-Warning "PresentMon needs an elevated terminal or membership in 'Performance Log Users'. Capture will likely fail."
}

$outDir = Join-Path $repo "bench\results\$Condition"
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

Write-Host "Condition '$Condition': $Runs run(s) x $Seconds s (+$Warmup s warmup), tracking $ProcessName"
if ($RecorderProcess) { Write-Host "Sampling recorder process '$RecorderProcess'" }

for ($run = 1; $run -le $Runs; $run++) {
    $gameProc = $null
    if (-not $ExternalGame) {
        $launchArgs = @($GameArgs) + @('--duration', [string]($Warmup + $Seconds + 5))
        $gameProc = Start-Process -FilePath $Game -ArgumentList $launchArgs -PassThru
    } else {
        Read-Host "Run $run - start or focus the game, then press Enter"
    }

    Start-Sleep -Seconds $Warmup

    $csv = Join-Path $outDir "run$run.csv"
    $pmArgs = @('--process_name', $ProcessName, '--output_file', $csv, '--timed', $Seconds,
                '--terminate_after_timed', '--stop_existing_session', '--no_console_stats')
    $pmProc = Start-Process -FilePath $pm -ArgumentList $pmArgs -PassThru -WindowStyle Hidden

    # Sample the recorder once a second while PresentMon records.
    $samples = @()
    $recorder = if ($RecorderProcess) { Get-Process -Name $RecorderProcess -ErrorAction SilentlyContinue | Select-Object -First 1 }
    if ($RecorderProcess -and -not $recorder) { Write-Warning "Recorder process '$RecorderProcess' isn't running." }
    $cores = [Environment]::ProcessorCount
    $prevCpu = if ($recorder) { $recorder.TotalProcessorTime.TotalMilliseconds } else { 0 }
    $prevWall = [Diagnostics.Stopwatch]::StartNew()
    while (-not $pmProc.HasExited) {
        Start-Sleep -Milliseconds 1000
        if ($recorder) {
            $recorder.Refresh()
            if ($recorder.HasExited) { $recorder = $null; continue }
            $cpu = $recorder.TotalProcessorTime.TotalMilliseconds
            $wall = $prevWall.Elapsed.TotalMilliseconds
            $samples += [pscustomobject]@{
                cpuPercent = 100.0 * ($cpu - $prevCpu) / ($wall * $cores)
                workingSetMB = $recorder.WorkingSet64 / 1MB
                privateMB = $recorder.PrivateMemorySize64 / 1MB
            }
            $prevCpu = $cpu
            $prevWall.Restart()
        }
    }

    if ($gameProc -and -not $gameProc.HasExited) { $gameProc.WaitForExit(15000) | Out-Null }

    if (-not (Test-Path $csv)) {
        Write-Warning "Run ${run}: PresentMon produced no CSV (exit code $($pmProc.ExitCode)). Is the terminal elevated?"
        continue
    }
    if ($samples.Count -gt 0) {
        $summary = [pscustomobject]@{
            process = $RecorderProcess
            avgCpuPercent = ($samples | Measure-Object cpuPercent -Average).Average
            maxWorkingSetMB = ($samples | Measure-Object workingSetMB -Maximum).Maximum
            avgPrivateMB = ($samples | Measure-Object privateMB -Average).Average
        }
        $summary | ConvertTo-Json | Set-Content -Encoding utf8 (Join-Path $outDir "run$run.recorder.json")
    }
    Write-Host "Run $run done -> $csv"
}

Write-Host "Done. Compare conditions with: .\bench\summarize.ps1"
