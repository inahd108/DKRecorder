# A/V sync test. Records stressgame's --sync pattern (a white flash and a beep on the same frame, once per
# second) and measures, for every second, how far the beep is from the flash in the recorded file.
#
#   .\bench\av-sync.ps1                      # 30 s, window capture, app audio on its own track
#   .\bench\av-sync.ps1 -Seconds 1800        # the 30-minute drift check from docs/PLAN.md
#   .\bench\av-sync.ps1 -File <mp4>          # analyse an existing recording only
#
# Positive offset = audio later than video. Needs ffmpeg/ffprobe on PATH and the UI closed (the engine
# accepts one client). You will hear a quiet beep each second while it runs.
param(
    [int]$Seconds = 30,
    [string]$File,
    [string]$Config = 'release',
    [switch]$NoAppAudio, # record the beep through desktop (endpoint loopback) instead of app audio
    [string]$MicDevice,  # e.g. a real microphone's id from audio.devices: it hears the speakers acoustically
    [double]$Threshold = 0, # dB onset threshold; default -40, or -70 with -Quiet
    [switch]$Quiet,      # beep at -50 dBFS: practically inaudible, still clear in a loopback recording
    [switch]$Clip,       # measure a replay-buffer clip instead of a recording
    [switch]$Shared      # record while the replay buffer runs (the recording starts mid-session)
)
if ($Threshold -eq 0) { $Threshold = if ($Quiet) { -70 } else { -40 } }
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$engineExe = Join-Path $root "build\$Config\engine\dkengine.exe"
$gameExe = Join-Path $root "build\$Config\tools\stressgame\stressgame.exe"

# The engine streams events (audio meters at 20 Hz) and drops clients that stop reading, so every wait
# keeps reading. One ReadLineAsync is kept pending across calls (a StreamReader allows only one).
$script:pending = $null
function Read-EngineLine([System.IO.StreamReader]$r, [int]$timeoutMs) {
    if (-not $script:pending) { $script:pending = $r.ReadLineAsync() }
    if (-not $script:pending.Wait($timeoutMs)) { return @{ timeout = $true } }
    $line = $script:pending.Result
    $script:pending = $null
    if ($null -eq $line) { throw 'engine closed the pipe' }
    return @{ timeout = $false; line = $line }
}

function Wait-Engine([System.IO.StreamReader]$r, [double]$seconds) {
    $deadline = (Get-Date).AddSeconds($seconds)
    while ((Get-Date) -lt $deadline) { $null = Read-EngineLine $r 100 }
}

function Invoke-Engine([System.IO.StreamWriter]$w, [System.IO.StreamReader]$r, [int]$id, [string]$method, [hashtable]$params = @{}) {
    $w.WriteLine((@{ id = $id; method = $method; params = $params } | ConvertTo-Json -Compress))
    $deadline = (Get-Date).AddSeconds(30)
    while ((Get-Date) -lt $deadline) {
        $read = Read-EngineLine $r 500
        if (-not $read.timeout -and $read.line -match "`"id`":$id[,}]") {
            $j = $read.line | ConvertFrom-Json
            if ($j.error) { throw "$method failed: $($j.error.message)" }
            return $j.result
        }
    }
    throw "$method timed out"
}

if (-not $File) {
    if (Get-Process DKRecorder -ErrorAction SilentlyContinue) { throw 'Close DKRecorder first: the engine accepts one client.' }
    # A dying engine keeps its single-instance mutex until it has fully exited (GPU teardown can take a
    # second), and a new engine that finds the mutex quietly exits. Wait for the old ones to be gone.
    $old = @(Get-Process dkengine, stressgame -ErrorAction SilentlyContinue)
    $old | Stop-Process -Confirm:$false -ErrorAction SilentlyContinue
    $old | Wait-Process -Timeout 10 -ErrorAction SilentlyContinue
    $engine = Start-Process $engineExe -ArgumentList '--no-tray' -PassThru
    $gameArgs = @('--sync', '--width', '1280', '--height', '720')
    if ($Quiet) { $gameArgs += '--quiet', '--background' } # inaudible, and behind your other windows
    $game = Start-Process $gameExe -ArgumentList $gameArgs -PassThru
    $pipe = $null
    try {
        Start-Sleep -Seconds 2
        if ($engine.HasExited) { throw "The engine exited at start (code $($engine.ExitCode)). Is another one running?" }
        $game.Refresh()
        $hwnd = [int64]$game.MainWindowHandle
        if ($hwnd -eq 0) { throw 'stressgame window not found' }
        # A freshly built engine can take a while to start (antivirus scans new binaries on first run).
        $pipe = [System.IO.Pipes.NamedPipeClientStream]::new('.', "dkrecorder-engine-$((Get-Process -Id $PID).SessionId)", 'InOut')
        $pipe.Connect(20000)
        $enc = [System.Text.UTF8Encoding]::new($false)
        $w = [System.IO.StreamWriter]::new($pipe, $enc); $w.NewLine = "`n"; $w.AutoFlush = $true
        $r = [System.IO.StreamReader]::new($pipe, $enc)
        $null = Invoke-Engine $w $r 1 'capture.set' @{ mode = 'window'; window = $hwnd }
        $null = Invoke-Engine $w $r 2 'audio.set' @{ multitrack = $true }
        $null = Invoke-Engine $w $r 3 'audio.set' @{ source = 'app'; enabled = (-not $NoAppAudio) }
        if ($MicDevice) { $null = Invoke-Engine $w $r 8 'audio.set' @{ source = 'mic'; device = $MicDevice } }
        if ($Clip) {
            $null = Invoke-Engine $w $r 10 'replay.set' @{ enabled = $true; seconds = 120 }
            Write-Host "Replay buffer on; saving a clip after $Seconds s"
            Wait-Engine $r $Seconds
            $start = Invoke-Engine $w $r 11 'replay.save'
            Write-Host ("Clip: {0:N1} s -> {1}" -f $start.seconds, $start.path)
            Wait-Engine $r 3 # written in the background
            $null = Invoke-Engine $w $r 12 'replay.set' @{ enabled = $false }
        } else {
            if ($Shared) {
                $null = Invoke-Engine $w $r 10 'replay.set' @{ enabled = $true; seconds = 120 }
                Wait-Engine $r 4 # the recording then starts in the middle of the encoder's stream
            }
            $start = Invoke-Engine $w $r 4 'record.start'
            Write-Host "Recording $Seconds s to $($start.path)$(if ($Shared) { ' (sharing the replay buffer encoder)' })"
            Wait-Engine $r $Seconds
            $stop = Invoke-Engine $w $r 5 'record.stop'
            Write-Host ("Stopped: {0} frames, {1} dropped, {2} lagged" -f $stop.frames, $stop.dropped, $stop.lagged)
            Wait-Engine $r 2 # remux
            if ($Shared) {
                # A clip of the same session covers the recording: both must show the same offset.
                $sharedClip = Invoke-Engine $w $r 13 'replay.save'
                Wait-Engine $r 3
                Write-Host "Clip of the same session: $($sharedClip.path)"
                $null = Invoke-Engine $w $r 12 'replay.set' @{ enabled = $false }
            }
        }
        $null = Invoke-Engine $w $r 6 'audio.set' @{ source = 'app'; enabled = $false }
        $null = Invoke-Engine $w $r 7 'engine.shutdown'
    } finally {
        if ($pipe) { $pipe.Dispose() }
        Stop-Process -Id $game.Id -ErrorAction SilentlyContinue -Confirm:$false
    }
    $engine.WaitForExit(10000) | Out-Null
    $File = $start.path
}

# ffmpeg logs to stderr, which Windows PowerShell turns into error records: don't stop on them.
$ErrorActionPreference = 'Continue'

# Streams and their track names.
$streams = ffprobe -v error -show_entries stream=index,codec_type:stream_tags=handler_name -of json $File | ConvertFrom-Json
$audio = @($streams.streams | Where-Object codec_type -eq 'audio')
Write-Host ''
Write-Host "File: $File"
Write-Host ('Audio tracks: ' + (($audio | ForEach-Object { "$($_.index)=$($_.tags.handler_name)" }) -join ', '))

# Video: mean luma per frame; a flash starts where luma crosses the midpoint between dark and bright.
$luma = ffmpeg -hide_banner -nostats -i $File -map 0:v:0 -vf 'signalstats,metadata=print:key=lavfi.signalstats.YAVG:file=-' -f null - 2>$null |
    Select-String -Pattern 'pts_time:([\d.]+)|YAVG=([\d.]+)' -AllMatches
$frames = @(); $time = $null
foreach ($m in $luma) {
    $g = $m.Matches[0].Groups
    if ($g[1].Success) { $time = [double]$g[1].Value } elseif ($null -ne $time) { $frames += [pscustomobject]@{ T = $time; Y = [double]$g[2].Value } }
}
$lo = ($frames.Y | Measure-Object -Minimum).Minimum; $hi = ($frames.Y | Measure-Object -Maximum).Maximum
$mid = ($lo + $hi) / 2
$flashes = @(); $prev = $hi
foreach ($f in $frames) { if ($f.Y -gt $mid -and $prev -le $mid) { $flashes += $f.T }; $prev = $f.Y }

function Get-Onsets([int]$streamIndex) {
    $out = ffmpeg -hide_banner -nostats -i $File -map "0:$streamIndex" -af "silencedetect=n=$($Threshold)dB:d=0.2" -f null - 2>&1
    @($out | Select-String 'silence_end: ([\d.]+)' | ForEach-Object { [double]$_.Matches[0].Groups[1].Value })
}

$report = foreach ($track in $audio) {
    $onsets = Get-Onsets $track.index
    $offsets = foreach ($v in $flashes) {
        $near = $onsets | Sort-Object { [math]::Abs($_ - $v) } | Select-Object -First 1
        if ($null -ne $near -and [math]::Abs($near - $v) -lt 0.3) { ($near - $v) * 1000 }
    }
    $offsets = @($offsets)
    $n = $offsets.Count
    $stats = if ($n) { $offsets | Measure-Object -Average -Minimum -Maximum } else { $null }
    $sd = if ($n -gt 1) { [math]::Sqrt(($offsets | ForEach-Object { ($_ - $stats.Average) * ($_ - $stats.Average) } | Measure-Object -Sum).Sum / ($n - 1)) } else { 0 }
    $k = [math]::Min(10, [math]::Floor($n / 2))
    $drift = if ($k -ge 1) { ($offsets | Select-Object -Last $k | Measure-Object -Average).Average - ($offsets | Select-Object -First $k | Measure-Object -Average).Average } else { 0 }
    [pscustomobject]@{
        Track     = $track.tags.handler_name
        Beeps     = $onsets.Count
        Matched   = "$n / $($flashes.Count)"
        'Mean ms' = if ($n) { [math]::Round($stats.Average, 1) } else { '-' }
        'SD ms'   = [math]::Round($sd, 1)
        'Min ms'  = if ($n) { [math]::Round($stats.Minimum, 1) } else { '-' }
        'Max ms'  = if ($n) { [math]::Round($stats.Maximum, 1) } else { '-' }
        'Drift ms' = [math]::Round($drift, 1)
    }
}
$report | Format-Table -AutoSize | Out-String -Width 160
Write-Host "Flashes found: $($flashes.Count) (luma $([math]::Round($lo)) to $([math]::Round($hi)))"
Write-Host 'Offset = beep onset minus flash onset in the file; positive = audio late. Drift = last 10 minus first 10.'
