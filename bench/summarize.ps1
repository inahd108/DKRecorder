<#
.SYNOPSIS
  Summarizes PresentMon captures from bench/run.ps1 into a markdown comparison table.

.DESCRIPTION
  For each condition folder under bench/results, it computes per run: average fps, 1% and 0.1% low fps
  (from the 99th and 99.9th percentile frame times), average GPU busy time and the dominant present mode.
  Runs are averaged per condition. If a 'baseline' condition exists, every other condition shows its fps
  delta against it. Writes bench/results/report.md and prints it.

  Handles both PresentMon 2.x column names (FrameTime, GPUBusy) and 1.x/v1 names (MsBetweenPresents, MsGPUActive).
#>
[CmdletBinding()]
param(
    [string] $ResultsDir = (Join-Path (Split-Path -Parent $PSScriptRoot) 'bench\results'),
    [string] $Baseline = 'baseline'
)

$ErrorActionPreference = 'Stop'

function Get-Percentile {
    param([double[]] $Sorted, [double] $P)
    if ($Sorted.Count -eq 0) { return [double]::NaN }
    $rank = [math]::Ceiling($P / 100.0 * $Sorted.Count) - 1
    return $Sorted[[math]::Min([math]::Max($rank, 0), $Sorted.Count - 1)]
}

function Get-Column {
    param($Row, [string[]] $Names)
    foreach ($n in $Names) { if ($Row.PSObject.Properties.Name -contains $n) { return $n } }
    return $null
}

function Measure-Run {
    param([string] $CsvPath)
    $rows = Import-Csv $CsvPath
    if (-not $rows) { return $null }
    $ftCol = Get-Column $rows[0] @('FrameTime', 'MsBetweenPresents')
    if (-not $ftCol) { throw "No frame-time column in $CsvPath" }
    $gpuCol = Get-Column $rows[0] @('GPUBusy', 'MsGPUActive')
    $modeCol = Get-Column $rows[0] @('PresentMode')

    $ft = [double[]]($rows | ForEach-Object { [double]$_.$ftCol } | Where-Object { $_ -gt 0 -and $_ -lt 1000 })
    if ($ft.Count -lt 10) { return $null }
    $sorted = [double[]]($ft | Sort-Object)
    $mean = ($ft | Measure-Object -Average).Average

    $gpu = $null
    if ($gpuCol) {
        $g = $rows | ForEach-Object { $_.$gpuCol } | Where-Object { $_ -and $_ -ne 'NA' } | ForEach-Object { [double]$_ }
        if ($g) { $gpu = ($g | Measure-Object -Average).Average }
    }
    $mode = if ($modeCol) { ($rows | Group-Object $modeCol | Sort-Object Count -Descending | Select-Object -First 1).Name } else { '' }

    [pscustomobject]@{
        Frames = $ft.Count
        AvgFps = 1000.0 / $mean
        Low1 = 1000.0 / (Get-Percentile $sorted 99)
        Low01 = 1000.0 / (Get-Percentile $sorted 99.9)
        GpuBusyMs = $gpu
        PresentMode = $mode
    }
}

if (-not (Test-Path $ResultsDir)) { throw "No results yet. Run bench/run.ps1 first." }

$conditions = foreach ($dir in Get-ChildItem $ResultsDir -Directory | Sort-Object Name) {
    $runs = @(Get-ChildItem $dir.FullName -Filter 'run*.csv' | Where-Object { $_.Name -notmatch 'recorder' } |
        ForEach-Object { Measure-Run $_.FullName } | Where-Object { $_ })
    if ($runs.Count -eq 0) { continue }
    $rec = @(Get-ChildItem $dir.FullName -Filter 'run*.recorder.json' | ForEach-Object { Get-Content $_.FullName -Raw | ConvertFrom-Json })
    [pscustomobject]@{
        Name = $dir.Name
        Runs = $runs.Count
        AvgFps = ($runs | Measure-Object AvgFps -Average).Average
        Low1 = ($runs | Measure-Object Low1 -Average).Average
        Low01 = ($runs | Measure-Object Low01 -Average).Average
        GpuBusyMs = if ($runs.GpuBusyMs -ne $null) { ($runs | Where-Object { $_.GpuBusyMs -ne $null } | Measure-Object GpuBusyMs -Average).Average } else { $null }
        PresentMode = ($runs | Group-Object PresentMode | Sort-Object Count -Descending | Select-Object -First 1).Name
        RecCpu = if ($rec) { ($rec | Measure-Object avgCpuPercent -Average).Average } else { $null }
        RecRam = if ($rec) { ($rec | Measure-Object maxWorkingSetMB -Maximum).Maximum } else { $null }
    }
}

if (-not $conditions) { throw "No usable captures found in $ResultsDir." }
$base = $conditions | Where-Object Name -eq $Baseline | Select-Object -First 1

function Format-Delta {
    param([double] $Value, [double] $Ref)
    if (-not $Ref) { return '' }
    $d = 100.0 * ($Value - $Ref) / $Ref
    return ' ({0:+0.0;-0.0}%)' -f $d
}

$lines = @(
    "# Recorder impact report",
    "",
    "Generated $(Get-Date -Format 'yyyy-MM-dd HH:mm') on $env:COMPUTERNAME. Higher fps is better; deltas are vs '$Baseline'.",
    "",
    "| Condition | Runs | Avg fps | 1% low | 0.1% low | GPU busy (ms) | Present mode | Recorder CPU | Recorder RAM |",
    "|---|---|---|---|---|---|---|---|---|"
)
foreach ($c in $conditions) {
    $isBase = $base -and $c.Name -eq $base.Name
    $avg = '{0:N1}' -f $c.AvgFps + $(if ($base -and -not $isBase) { Format-Delta $c.AvgFps $base.AvgFps })
    $l1 = '{0:N1}' -f $c.Low1 + $(if ($base -and -not $isBase) { Format-Delta $c.Low1 $base.Low1 })
    $l01 = '{0:N1}' -f $c.Low01
    $gpu = if ($c.GpuBusyMs -ne $null) { '{0:N2}' -f $c.GpuBusyMs } else { 'n/a' }
    $cpu = if ($c.RecCpu -ne $null) { '{0:N2}%' -f $c.RecCpu } else { '-' }
    $ram = if ($c.RecRam -ne $null) { '{0:N0} MB' -f $c.RecRam } else { '-' }
    $lines += "| $($c.Name) | $($c.Runs) | $avg | $l1 | $l01 | $gpu | $($c.PresentMode) | $cpu | $ram |"
}

$report = Join-Path $ResultsDir 'report.md'
$lines | Set-Content -Encoding utf8 $report
$lines | ForEach-Object { Write-Host $_ }
Write-Host "`nSaved $report"
