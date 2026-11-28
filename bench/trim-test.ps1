<#
.SYNOPSIS
  Checks clip.trim end to end: FFmpeg makes a test MP4 (20 s, 60 fps, keyframe every 2 s, two AAC tracks)
  in %TEMP%\dk-trim-test, the engine trims it, and ffprobe checks the copy. Runs without windows.

.EXAMPLE
  .\bench\trim-test.ps1                  # trim 7.3-15.0 s: expect a copy from the 6 s keyframe, 9 s long
  .\bench\trim-test.ps1 -Start 0 -End 4
#>
[CmdletBinding()]
param(
    [double] $Start = 7.3,
    [double] $End = 15.0,
    [ValidateSet('debug', 'release')] [string] $Config = 'release'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$engineExe = Join-Path $root "build\$Config\engine\dkengine.exe"
$dir = Join-Path $env:TEMP 'dk-trim-test'
New-Item -ItemType Directory -Force $dir | Out-Null
Get-ChildItem $dir -Filter '*.mp4' | Remove-Item
$source = Join-Path $dir 'source.mp4'
& ffmpeg -hide_banner -nostdin -loglevel error -y -f lavfi -i 'testsrc2=s=1280x720:r=60:d=20' `
    -f lavfi -i 'sine=f=440:d=20' -f lavfi -i 'sine=f=880:d=20' -map 0 -map 1 -map 2 `
    -c:v libx264 -g 120 -keyint_min 120 -sc_threshold 0 -bf 0 -pix_fmt yuv420p -c:a aac -b:a 128k $source
if (-not (Test-Path $source)) { throw 'ffmpeg could not make the test file' }

if (Get-Process DKRecorder -ErrorAction SilentlyContinue) { throw 'Close DKRecorder first: the engine accepts one client.' }
$old = @(Get-Process dkengine -ErrorAction SilentlyContinue)
$old | Stop-Process -Confirm:$false -ErrorAction SilentlyContinue
$old | Wait-Process -Timeout 10 -ErrorAction SilentlyContinue
$engine = Start-Process $engineExe -ArgumentList '--no-tray' -WindowStyle Hidden -PassThru
$pipe = [System.IO.Pipes.NamedPipeClientStream]::new('.', "dkrecorder-engine-$((Get-Process -Id $PID).SessionId)", 'InOut')
$result = $null
try {
    $pipe.Connect(20000)
    $enc = [System.Text.UTF8Encoding]::new($false)
    $w = [System.IO.StreamWriter]::new($pipe, $enc); $w.NewLine = "`n"; $w.AutoFlush = $true
    $r = [System.IO.StreamReader]::new($pipe, $enc)
    $pending = $null
    $w.WriteLine((@{ id = 1; method = 'clip.trim'; params = @{ path = $source; start = $Start; end = $End } } | ConvertTo-Json -Compress))
    $deadline = (Get-Date).AddSeconds(30)
    while ((Get-Date) -lt $deadline -and -not $result) {
        if (-not $pending) { $pending = $r.ReadLineAsync() }
        if (-not $pending.Wait(200)) { continue }
        $line = $pending.Result; $pending = $null
        if ($line -match '"id":1[,}]') { Write-Host "clip.trim -> $line" }
        elseif ($line -match '"event":"clip\.(trimmed|failed)"') { $result = ($line | ConvertFrom-Json); Write-Host "event: $line" }
    }
    $w.WriteLine('{"id":2,"method":"engine.shutdown","params":{}}')
} finally {
    $pipe.Dispose()
    if (-not $engine.WaitForExit(10000)) { Stop-Process -Id $engine.Id -Confirm:$false }
}
if (-not $result -or $result.event -ne 'clip.trimmed') { throw 'The trim failed or timed out' }

$ErrorActionPreference = 'Continue'
$out = $result.data.path
$probe = & ffprobe -v error -show_entries 'format=duration:stream=index,codec_type,start_time,duration' -of json $out | ConvertFrom-Json
Write-Host ("Trimmed: source {0:N2}-{1:N2} s, {2:N2} s long -> {3}" -f $result.data.start, $result.data.end, $result.data.seconds, (Split-Path $out -Leaf))
Write-Host ("File: {0:N2} s, {1} streams" -f [double]$probe.format.duration, $probe.streams.Count)
$probe.streams | ForEach-Object { Write-Host ("  #{0} {1,-5} start {2,6:N3} s, {3,6:N3} s long" -f $_.index, $_.codec_type, [double]$_.start_time, [double]$_.duration) }
$firstKey = & ffprobe -v error -select_streams v:0 -show_entries packet=pts_time,flags -of csv=p=0 -read_intervals '%+#1' $out
Write-Host "First video packet: $firstKey"
Write-Host "Source untouched: $((Get-Item $source).Length) bytes"
