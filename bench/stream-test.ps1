<#
.SYNOPSIS
  Streams to a local RTMP server (FFmpeg listening) and checks what arrives. Runs entirely in the
  background: FFmpeg and the engine are hidden, the test window is quiet and sits behind your windows.

.EXAMPLE
  .\bench\stream-test.ps1                 # 20 s stream, then ffprobe the received FLV
  .\bench\stream-test.ps1 -Reconnect      # the server drops mid-stream and comes back
  .\bench\stream-test.ps1 -NoServer       # nothing listening: the engine must give up cleanly
#>
[CmdletBinding()]
param(
    [int] $Seconds = 20,
    [int] $Bitrate = 6000,
    [int] $Port = 1935,
    [ValidateSet('debug', 'release')] [string] $Config = 'release',
    [string] $OutDir = (Join-Path $env:TEMP 'dk-stream-test'),
    [switch] $Reconnect,
    [switch] $NoServer,
    # Streams a studio scene (capture + lower-third bar + text + translucent logo) and saves a frame as PNG.
    [switch] $Scene
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$engineExe = Join-Path $root "build\$Config\engine\dkengine.exe"
$gameExe = Join-Path $root "build\$Config\tools\stressgame\stressgame.exe"
$ffmpeg = (Get-Command ffmpeg -ErrorAction Stop).Source
$ffprobe = (Get-Command ffprobe -ErrorAction Stop).Source
New-Item -ItemType Directory -Force $OutDir | Out-Null

$script:pending = $null
$script:states = [System.Collections.Generic.List[string]]::new()
$script:lastStream = $null
$script:renderMs = [System.Collections.Generic.List[double]]::new()
$script:composited = $false
function Read-EngineLine([System.IO.StreamReader]$r, [int]$timeoutMs) {
    if (-not $script:pending) { $script:pending = $r.ReadLineAsync() }
    if (-not $script:pending.Wait($timeoutMs)) { return @{ timeout = $true } }
    $line = $script:pending.Result
    $script:pending = $null
    if ($null -eq $line) { throw 'engine closed the pipe' }
    if ($line -match '"event":"stream\.state"') {
        $d = ($line | ConvertFrom-Json).data
        $text = "{0,6:N1}s  {1}{2}" -f ((Get-Date) - $script:t0).TotalSeconds, $d.state, $(if ($d.error) { " - $($d.error)" })
        $script:states.Add($text)
        Write-Host "  stream: $text"
    } elseif ($line -match '"event":"engine\.stats"') {
        $j = $line | ConvertFrom-Json
        if ($j.data.video.stream) { $script:lastStream = $j.data.video.stream }
        if ($j.data.video) {
            $script:renderMs.Add([double]$j.data.video.renderMs)
            $script:composited = $j.data.video.scene.composited
        }
    } elseif ($line -match '"event":"scene\.loaded"') {
        $d = ($line | ConvertFrom-Json).data
        Write-Host "  scene.loaded: $(@($d.layers | ForEach-Object { '{0} {1}x{2}{3}' -f $_.id, $_.width, $_.height, $(if ($_.error) { " ($($_.error))" }) }) -join ', ')"
    }
    return @{ timeout = $false; line = $line }
}
function Wait-Engine([System.IO.StreamReader]$r, [double]$seconds) {
    $deadline = (Get-Date).AddSeconds($seconds)
    while ((Get-Date) -lt $deadline) { $null = Read-EngineLine $r 100 }
}
function Invoke-Engine([System.IO.StreamWriter]$w, [System.IO.StreamReader]$r, [int]$id, [string]$method, [hashtable]$params = @{}) {
    $w.WriteLine((@{ id = $id; method = $method; params = $params } | ConvertTo-Json -Compress -Depth 8))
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
function Start-Listener([string]$file) {
    Remove-Item $file, "$file.log" -ErrorAction SilentlyContinue
    # No console window at all (CreateNoWindow); FFmpeg writes its errors to a report file instead.
    $psi = [System.Diagnostics.ProcessStartInfo]::new($ffmpeg)
    $psi.Arguments = "-hide_banner -nostdin -loglevel error -y -listen 1 -f flv -i rtmp://127.0.0.1:$Port/live/test -c copy `"$file`""
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.EnvironmentVariables['FFREPORT'] = "file=$($file.Replace('\', '/').Replace(':', '\:')).log:level=16"
    [System.Diagnostics.Process]::Start($psi)
}

if (Get-Process DKRecorder -ErrorAction SilentlyContinue) { throw 'Close DKRecorder first: the engine accepts one client.' }
$old = @(Get-Process dkengine, stressgame -ErrorAction SilentlyContinue)
$old | Stop-Process -Confirm:$false -ErrorAction SilentlyContinue
$old | Wait-Process -Timeout 10 -ErrorAction SilentlyContinue

$files = @()
$listener = $null
if (-not $NoServer) {
    $files += Join-Path $OutDir 'part1.flv'
    $listener = Start-Listener $files[0]
}
$engine = Start-Process $engineExe -ArgumentList '--no-tray' -WindowStyle Hidden -PassThru
$game = Start-Process $gameExe -ArgumentList '--sync', '--quiet', '--pulse', '--background', '--width', '1280', '--height', '720' -PassThru
$pipe = $null
$script:t0 = Get-Date
try {
    Start-Sleep -Seconds 2
    if ($engine.HasExited) { throw "The engine exited at start (code $($engine.ExitCode))." }
    $game.Refresh()
    $hwnd = [int64]$game.MainWindowHandle
    if ($hwnd -eq 0) { throw 'stressgame window not found' }
    $pipe = [System.IO.Pipes.NamedPipeClientStream]::new('.', "dkrecorder-engine-$((Get-Process -Id $PID).SessionId)", 'InOut')
    $pipe.Connect(20000)
    $enc = [System.Text.UTF8Encoding]::new($false)
    $w = [System.IO.StreamWriter]::new($pipe, $enc); $w.NewLine = "`n"; $w.AutoFlush = $true
    $r = [System.IO.StreamReader]::new($pipe, $enc)
    $null = Invoke-Engine $w $r 1 'capture.set' @{ mode = 'window'; window = $hwnd }
    $null = Invoke-Engine $w $r 2 'audio.set' @{ source = 'app'; enabled = $true }
    if ($Scene) {
        $logo = Join-Path $OutDir 'logo.png'
        & $ffmpeg -hide_banner -nostdin -loglevel error -y -f lavfi -i 'testsrc2=s=480x270' `
            -vf 'format=rgba,colorchannelmixer=aa=0.6' -frames:v 1 $logo
        $title = "DKRecorder $([char]0x00B7) scene test $([char]0x00DC)$([char]0x00F1)$([char]0x00EF)c$([char]0x00F6)d$([char]0x00E9)"
        $items = @(
            @{ id = 'capture'; kind = 'capture' },
            @{ id = 'bar'; kind = 'color'; fill = '#B0101418'; anchor = 'bottom-left'; x = 0; y = 0; w = 1920; h = 150 },
            @{ id = 'title'; kind = 'text'; text = $title; size = 56; anchor = 'bottom-left'; x = 48; y = 44 },
            @{ id = 'logo'; kind = 'image'; path = $logo; anchor = 'top-right'; x = 32; y = 32; w = 360 },
            @{ id = 'missing'; kind = 'image'; path = (Join-Path $OutDir 'does-not-exist.png') }
        )
        $set = Invoke-Engine $w $r 9 'scene.set' @{ items = $items }
        Write-Host "scene.set -> applied $($set.applied), pass-through $($set.passThrough)"
        $set.layers | ForEach-Object { Write-Host ("  {0}: {1}x{2}{3}" -f $_.id, $_.width, $_.height, $(if ($_.error) { " ($($_.error))" })) }
    }

    $script:t0 = Get-Date
    $start = Invoke-Engine $w $r 3 'stream.start' @{ server = "rtmp://127.0.0.1:$Port/live"; key = 'test'; bitrate = $Bitrate }
    Write-Host "stream.start -> $($start.state) ($($start.server), $($start.bitrate) kb/s)"
    if ($NoServer) {
        Wait-Engine $r 25 # four attempts, then "failed"
    } elseif ($Reconnect) {
        Wait-Engine $r ($Seconds / 2)
        Write-Host '  server: dropping the connection'
        Stop-Process -Id $listener.Id -Confirm:$false -ErrorAction SilentlyContinue
        $listener.WaitForExit(5000) | Out-Null
        Start-Sleep -Seconds 3
        $files += Join-Path $OutDir 'part2.flv'
        $listener = Start-Listener $files[1]
        Write-Host '  server: back up'
        Wait-Engine $r ($Seconds / 2 + 4)
    } else {
        Wait-Engine $r $Seconds
    }
    if ($script:lastStream) {
        $s = $script:lastStream
        Write-Host ("Last stats: state {0}, {1:N1} s, {2} kb/s (target {3}), {4} frames, {5} dropped, {6} reconnects, {7}" -f `
            $s.state, $s.seconds, $s.kbps, $s.targetKbps, $s.frames, $s.dropped, $s.reconnects, $s.encoder)
    }
    if ($script:renderMs.Count) {
        $m = $script:renderMs | Measure-Object -Average -Maximum
        Write-Host ("Render tick: avg {0:N2} ms, max {1:N2} ms (last tick per stats event), scene composited: {2}" -f $m.Average, $m.Maximum, $script:composited)
    }
    $null = Invoke-Engine $w $r 4 'stream.stop'
    Wait-Engine $r 2
    $null = Invoke-Engine $w $r 5 'audio.set' @{ source = 'app'; enabled = $false }
    $null = Invoke-Engine $w $r 6 'engine.shutdown'
} finally {
    if ($pipe) { $pipe.Dispose() }
    Stop-Process -Id $game.Id -ErrorAction SilentlyContinue -Confirm:$false
    if (-not $engine.WaitForExit(10000)) { Stop-Process -Id $engine.Id -Confirm:$false -ErrorAction SilentlyContinue }
    if ($listener -and -not $listener.WaitForExit(10000)) { Stop-Process -Id $listener.Id -Confirm:$false -ErrorAction SilentlyContinue }
}

# PowerShell 5.1 turns native stderr into terminating errors under 'Stop', even when redirected; a file
# cut off by the server dying makes ffprobe complain, which is expected here.
$ErrorActionPreference = 'Continue'
Write-Host ''
Write-Host "Stream states:"; $script:states | ForEach-Object { Write-Host "  $_" }
foreach ($f in $files) {
    if (-not (Test-Path $f) -or (Get-Item $f).Length -eq 0) { Write-Host "$f : nothing received"; continue }
    $probe = & $ffprobe -v error -show_entries 'format=duration,bit_rate:stream=codec_type,codec_name,width,height,r_frame_rate,sample_rate,channels' -of json $f 2>$null | ConvertFrom-Json
    $frames = & $ffprobe -v error -select_streams v:0 -count_packets -show_entries stream=nb_read_packets -of csv=p=0 $f 2>$null
    Write-Host ("{0}: {1:N1} s, {2:N0} kb/s overall, {3} video packets" -f (Split-Path $f -Leaf), [double]$probe.format.duration, ([double]$probe.format.bit_rate / 1000), $frames)
    foreach ($st in $probe.streams) {
        if ($st.codec_type -eq 'video') { Write-Host "  video: $($st.codec_name) $($st.width)x$($st.height) @ $($st.r_frame_rate)" }
        else { Write-Host "  audio: $($st.codec_name) $($st.sample_rate) Hz, $($st.channels) ch" }
    }
    $errors = Get-Content "$f.log" -ErrorAction SilentlyContinue | Where-Object { $_ -notmatch '^(Command line|"|ffmpeg|Report written|\s*$)' }
    if ($errors) { Write-Host "  server log: $($errors -join ' | ')" }
    if ($Scene) {
        $png = [IO.Path]::ChangeExtension($f, '.png')
        & $ffmpeg -hide_banner -nostdin -loglevel error -y -ss ([double]$probe.format.duration / 2) -i $f -frames:v 1 $png 2>$null
        Write-Host "  frame: $png"
    }
}
