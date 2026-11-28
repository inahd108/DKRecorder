# Engine load without admin rights: the engine's share of each GPU engine (3D, video processing, video
# encode/decode, copy) from Windows' per-process GPU counters, plus engine CPU, RAM and capture rate.
#
#   .\bench\engine-load.ps1 -Game                         # replay buffer on, capturing a moving test window
#   .\bench\engine-load.ps1 -Game -Preview                # ...with a preview attached, as if the UI were open
#   .\bench\engine-load.ps1 -Game -Engine <old dkengine>  # compare builds
#   .\bench\engine-load.ps1 -Game -Scene                  # with a studio scene (bar, text, logo) composited
#
# The test window opens behind yours (no focus, -50 dBFS beep) and fades through greys so every frame
# changes. Close DKRecorder first: the engine accepts one client.
param([int]$Seconds = 20, [switch]$Preview, [switch]$Scene, [switch]$NoReplay, [string]$Label = 'run', [switch]$Game, [switch]$ScreenCapture,
      [string[]]$GameArgs = @('--sync', '--quiet', '--pulse', '--background', '--width', '1280', '--height', '720'),
      [string]$Engine = (Join-Path (Split-Path $PSScriptRoot) 'build\release\engine\dkengine.exe'))
$ErrorActionPreference = 'Stop'
$old = @(Get-Process dkengine -ErrorAction SilentlyContinue); $old | Stop-Process -Confirm:$false -ErrorAction SilentlyContinue; $old | Wait-Process -Timeout 10 -ErrorAction SilentlyContinue
$proc = Start-Process $Engine -ArgumentList '--no-tray' -PassThru
$gameProc = $null
if ($Game) {
    # A moving test game behind your windows (no focus, no sound), captured as a window at 60 fps.
    Get-Process stressgame -ErrorAction SilentlyContinue | Stop-Process -Confirm:$false
    $gameProc = Start-Process (Join-Path (Split-Path $PSScriptRoot) 'build\release\tools\stressgame\stressgame.exe') -ArgumentList ($GameArgs + @('--duration', ($Seconds + 12))) -PassThru
    Start-Sleep -Seconds 2
    $gameProc.Refresh()
}
$pipe = [System.IO.Pipes.NamedPipeClientStream]::new('.', "dkrecorder-engine-$((Get-Process -Id $PID).SessionId)", 'InOut'); $pipe.Connect(20000)
$enc = [System.Text.UTF8Encoding]::new($false); $w = [System.IO.StreamWriter]::new($pipe, $enc); $w.NewLine = "`n"; $w.AutoFlush = $true
$r = [System.IO.StreamReader]::new($pipe, $enc)
$script:pending = $null; $script:id = 0; $script:stats = $null
function Read-Line([int]$ms) { if (-not $script:pending) { $script:pending = $r.ReadLineAsync() }; if (-not $script:pending.Wait($ms)) { return $null }; $l = $script:pending.Result; $script:pending = $null; return $l }
function Pump([double]$s) { $d = (Get-Date).AddSeconds($s); while ((Get-Date) -lt $d) { $l = Read-Line 100; if ($l -match '"engine.stats"') { $script:stats = $l } } }
function Rpc($m, $p = @{}) { $script:id++; $id = $script:id; $w.WriteLine((@{ id = $id; method = $m; params = $p } | ConvertTo-Json -Compress -Depth 8)); $d = (Get-Date).AddSeconds(30); while ((Get-Date) -lt $d) { $l = Read-Line 300; if ($l -match "`"id`":$id[,}]") { return $l }; if ($l -match '"engine.stats"') { $script:stats = $l } }; 'timeout' }
try {
    if ($gameProc -and -not $ScreenCapture) { "capture.set: " + (Rpc 'capture.set' @{ mode = 'window'; window = [int64]$gameProc.MainWindowHandle }) }
    if ($Scene) {
        $logo = Join-Path $env:TEMP 'dk-engine-load-logo.png'
        & ffmpeg -hide_banner -nostdin -loglevel error -y -f lavfi -i 'testsrc2=s=480x270' -vf 'format=rgba,colorchannelmixer=aa=0.6' -frames:v 1 $logo
        $items = @(
            @{ id = 'capture'; kind = 'capture' },
            @{ id = 'bar'; kind = 'color'; fill = '#B0101418'; anchor = 'bottom-left'; x = 0; y = 0; w = 1920; h = 150 },
            @{ id = 'title'; kind = 'text'; text = 'DKRecorder engine load'; size = 56; anchor = 'bottom-left'; x = 48; y = 44 },
            @{ id = 'logo'; kind = 'image'; path = $logo; anchor = 'top-right'; x = 32; y = 32; w = 360 }
        )
        "scene.set: " + (Rpc 'scene.set' @{ items = $items })
    }
    if (-not $NoReplay) { $null = Rpc 'replay.set' @{ enabled = $true; seconds = 120 } }
    if ($Preview) { $null = Rpc 'preview.attach' @{ width = 839; height = 471; scale = 1.25 } }
    Pump 4 # settle
    $enginePid = $proc.Id
    # GPU engine counters: one instance per process, adapter and engine. Sum the engine's per engine type.
    # Sample in a background job so this script keeps reading engine events (the engine drops clients
    # that stop reading, and stats must be fresh).
    # Flatten inside the job: nested counter objects don't survive the trip back from a job.
    $job = Start-Job -ScriptBlock {
        param($n)
        Get-Counter -Counter '\GPU Engine(*)\Utilization Percentage' -SampleInterval 1 -MaxSamples $n -ErrorAction SilentlyContinue |
            ForEach-Object { $_.CounterSamples | ForEach-Object { [pscustomobject]@{ Path = $_.InstanceName; Value = $_.CookedValue } } }
    } -ArgumentList $Seconds
    $fps = @()
    $deadline = (Get-Date).AddSeconds($Seconds + 1)
    while ((Get-Date) -lt $deadline) { Pump 1; if ($script:stats) { $fps += (($script:stats | ConvertFrom-Json).data.video.captureFps) } }
    $rows = @(Receive-Job -Job $job -Wait -AutoRemoveJob)
    $samples = 1..$Seconds
    $parse = { param($row) if ($row.Path -match 'luid_0x\w+_(0x\w+)_phys_\d+_eng_\d+_engtype_(.+)$') { [pscustomobject]@{ Gpu = $Matches[1]; Engine = $Matches[2]; Value = $row.Value } } }
    $own = $rows | Where-Object { $_.Path -match "^pid_$enginePid`_" } | ForEach-Object { & $parse $_ }
    $all = $rows | ForEach-Object { & $parse $_ }
    $n = [math]::Max(1, $samples.Count)
    "== $Label ($n s){0}{1}{2}" -f $(if ($Preview) { ', preview attached' }), $(if ($NoReplay) { ', replay off' }), $(if ($Scene) { ', scene composited' })
    "engine GPU time (% of each engine, averaged):"
    $own | Group-Object Gpu, Engine | ForEach-Object { '  {0,-28} {1,6:N1} %' -f $_.Name, (($_.Group | Measure-Object Value -Sum).Sum / $n) } | Sort-Object
    "whole GPU, busiest engines (all processes):"
    $all | Group-Object Gpu, Engine | ForEach-Object { [pscustomobject]@{ Name = $_.Name; Avg = ($_.Group | Measure-Object Value -Sum).Sum / $n } } |
        Where-Object Avg -gt 0.5 | Sort-Object Avg -Descending | Select-Object -First 6 | ForEach-Object { '  {0,-28} {1,6:N1} %' -f $_.Name, $_.Avg }
    if ($script:stats) { $d = ($script:stats | ConvertFrom-Json).data; '  engine CPU {0:N1} %, private {1:N0} MB, replay {2:N0} MB, capture {3:N0} fps (avg over the run)' -f $d.cpu, $d.privateMB, $d.video.replay.megabytes, (($fps | Measure-Object -Average).Average) }
} finally {
    try { $null = Rpc 'engine.shutdown' } catch {}
    $pipe.Dispose()
    $proc.WaitForExit(10000) | Out-Null
    if ($gameProc) { Stop-Process -Id $gameProc.Id -Confirm:$false -ErrorAction SilentlyContinue }
}
