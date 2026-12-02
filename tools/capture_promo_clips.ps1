param(
    [string[]]$Clips = @(
        "weather_overhead_035",
        "weather_release_035",
        "weather_cloud_structure_035",
        "weather_windshield_035",
        "regional_scenery_035"
    ),
    [string]$OutRoot = "dist/promo-0.3.5",
    [bool]$Portrait = $true,
    [bool]$Encode = $true,
    [bool]$PurgeFrames = $true
)

# Captures scripted promo clips IN PARALLEL (one OpenSky process per clip),
# encoding each clip to 1080x1920 60 fps H.264/AAC and purging its PPM frames
# the moment its process exits, so peak disk stays within budget.
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$exe = Join-Path $root "sim_engine/OpenSky.exe"
if (!(Test-Path $exe)) { Write-Error "OpenSky.exe not built (sim_engine/OpenSky.exe missing)"; exit 127 }
$releaseVideos = Join-Path $root "docs/videos/releases/0.3.5"
if ($Encode) { New-Item -ItemType Directory -Force $releaseVideos | Out-Null }

$procs = @()
foreach ($clip in $Clips) {
    $dir = Join-Path $OutRoot $clip
    New-Item -ItemType Directory -Force $dir | Out-Null
    $argList = @("--promo-clip", $clip)
    if ($Portrait) { $argList += "--portrait-promo" }
    $argList += @("--autotest", $dir)
    Write-Host "[START] $clip"
    $p = Start-Process -FilePath $exe -ArgumentList $argList -WorkingDirectory $root `
        -RedirectStandardOutput (Join-Path $OutRoot "$clip.out.log") `
        -RedirectStandardError  (Join-Path $OutRoot "$clip.err.log") `
        -PassThru -NoNewWindow
    $procs += [pscustomobject]@{ Clip = $clip; Dir = $dir; Proc = $p; Started = Get-Date; Done = $false; Mp4 = $null }
    Start-Sleep -Seconds 2
}

function Finish-Clip($entry) {
    $entry.Done = $true
    $clip = $entry.Clip; $dir = $entry.Dir
    $wall = [math]::Round(((Get-Date) - $entry.Started).TotalSeconds, 1)
    $frames = @(Get-ChildItem (Join-Path $dir "frames") -Filter "frame_*.ppm" -ErrorAction SilentlyContinue).Count
    $wav = Test-Path (Join-Path $dir "cockpit_audio.wav")
    if ($Encode -and $frames -gt 0) {
        $mp4 = Join-Path $releaseVideos "opensky-promo-$clip.mp4"
        $audioArgs = @()
        if ($wav) { $audioArgs = @("-i", (Join-Path $dir "cockpit_audio.wav"), "-c:a", "aac", "-b:a", "192k", "-shortest") }
        & ffmpeg -y -v error -framerate 60 -i (Join-Path $dir "frames/frame_%05d.ppm") @audioArgs `
            -c:v libx264 -preset medium -crf 17 -pix_fmt yuv420p -movflags +faststart $mp4
        if (Test-Path $mp4) { $entry.Mp4 = $mp4 }
        if ($entry.Mp4 -and $PurgeFrames) { Remove-Item (Join-Path $dir "frames") -Recurse -Force -ErrorAction SilentlyContinue }
    }
    $script:summary += [pscustomobject]@{
        Clip = $clip; Frames = $frames; Audio = $wav
        Exit = $entry.Proc.ExitCode; Wall_s = $wall; Mp4 = $entry.Mp4
    }
    Write-Host "[DONE] $clip frames=$frames wall=${wall}s exit=$($entry.Proc.ExitCode) mp4=$($entry.Mp4)"
}

$summary = @()
# Poll: finish + encode each clip as soon as its process exits (frees disk early).
while (@($procs | Where-Object { -not $_.Done }).Count -gt 0) {
    foreach ($entry in $procs) {
        if (-not $entry.Done -and $entry.Proc.HasExited) { Finish-Clip $entry }
    }
    Start-Sleep -Seconds 5
}

Write-Host "`n=== CAPTURE SUMMARY ==="
$summary | Format-Table -AutoSize
$bad = $summary | Where-Object { $_.Frames -eq 0 -or -not $_.Mp4 }
if ($bad) { Write-Warning ("Incomplete: " + (($bad | ForEach-Object Clip) -join ", ")); exit 1 }
exit 0
