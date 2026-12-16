param(
    [Parameter(Mandatory)][string]$Path,
    [ValidateSet("aac", "pcm_s16le")][string]$Codec = "pcm_s16le"
)
$ErrorActionPreference = "Stop"
$probe = & ffprobe -v error -show_streams -show_format -show_packets -show_entries 'packet=stream_index,pts_time,flags:stream=index,codec_name,profile,width,height,r_frame_rate,sample_rate,channels:format=duration' -of json $Path
if ($LASTEXITCODE) { throw "FFprobe failed for $Path" }
$media = ($probe -join [Environment]::NewLine) | ConvertFrom-Json
$video, $audio = $media.streams
if ($media.streams.Count -ne 2 -or $video.codec_name -ne "h264" -or
    $video.width -ne 1920 -or $video.height -ne 1080 -or $video.r_frame_rate -ne "30/1" -or
    $audio.codec_name -ne $Codec -or $audio.channels -ne 2 -or $audio.sample_rate -ne 48000 -or
    ($Codec -eq 'aac' -and $audio.profile -ne 'LC')) { throw "Incorrect recording streams in $Path" }
if ([Math]::Abs([double]$media.format.duration - 4.0) -gt 0.002) { throw "Unexpected duration" }
$frames = 0
$packets = 0
$lastAudio = -1
foreach ($packet in $media.packets) {
    $pts = [double]$packet.pts_time
    if ($packet.stream_index -eq $video.index) {
        if ([Math]::Abs($pts - $frames / 30) -gt 0.0011 -or
            $packet.flags.Contains('K') -ne (($frames % 60) -eq 0)) { throw "Incorrect timing or IDR at frame $frames" }
        $frames++
    } else {
        if ($pts -le $lastAudio) { throw "Audio timestamps out of order" }
        if ($Codec -eq 'aac' -and [Math]::Abs($pts - ($packets - 1) * 1024 / 48000) -gt 0.0015) {
            throw "Incorrect AAC PTS at packet $packets"
        }
        $lastAudio = $pts
        $packets++
    }
}
if ($frames -ne 120 -or $lastAudio -lt 3.97 -or ($Codec -eq 'aac' -and $packets -ne 189)) {
    throw "Unexpected video or audio packet count"
}
$samples = & ffprobe -v error -select_streams a:0 -show_entries frame=nb_samples -of csv=p=0 $Path |
    Measure-Object -Sum
if ($LASTEXITCODE -or $samples.Sum -ne 192000) { throw "Expected 192000 decoded samples per channel" }
& ffmpeg -v error -xerror -i $Path -map 0:v:0 -map 0:a:0 -f null -
if ($LASTEXITCODE) { throw "Recording decode failed" }
& ffmpeg -v error -xerror -ss 2.3 -i $Path -frames:v 1 -abort_on empty_output -f null -
if ($LASTEXITCODE) { throw "Recording seek failed" }
Write-Host "Verified 4 s H.264, $frames frames, $packets $Codec packets, stereo 48 kHz, decode and seek."
