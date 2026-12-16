$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$Build = "$Root\build\mingw"
. "$PSScriptRoot\mingw.ps1"
$CompilerBin = Get-MingwBin
Write-Host "MinGW toolchain $CompilerBin"
New-Item -ItemType Directory -Force -Path $Build | Out-Null
$Flags = @("-O2", "-I$Root\common", "-I$Root\third_party\minih264",
    "-I$Root\third_party\libyuv\include", "-I$Root\daemon_elf\include", "-DTEST_VIDEO_PIPELINE")
$Objects = @()
foreach ($src in @("tests\test_mkv.c", "tests\aac_fixture.c", "daemon_elf\source\recorder_config.c",
        "daemon_elf\source\audio_encoder.c", "common\mkv_muxer.c", "common\ps4_detile.c",
        "third_party\minih264\minih264e.c")) {
    $obj = Join-Path $Build "$([IO.Path]::GetFileName($src)).o"
    Invoke-MingwCompiler "$CompilerBin\gcc.exe" "$Build\tmp" ($Flags + @('-std=c11', '-c', "$Root\$src", '-o', $obj))
    $Objects += $obj
}
$Sources = & "$Root\scripts\libyuv_sources.ps1" | ForEach-Object { "$Root\third_party\libyuv\source\$_" }
$Exe = "$Build\test_mkv.exe"
Invoke-MingwCompiler "$CompilerBin\g++.exe" "$Build\tmp" ($Flags + @('-std=c++17', "$Root\daemon_elf\source\video_encoder.cpp") + $Sources + $Objects + @('-o', $Exe))
& $Exe "$Build\test_out.mkv"
if ($LASTEXITCODE) { throw "Recording test failed" }
if (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue) -or
    -not (Get-Command ffprobe -ErrorAction SilentlyContinue)) {
    Write-Warning "FFmpeg and FFprobe required for the AAC fixture and media checks. Only LPCM smoke test ran."
    return
}
& "$PSScriptRoot\verify_recording.ps1" "$Build\test_out.mkv" pcm_s16le
& ffmpeg -v error -y -i "$Build\test_out.mkv" -map 0:a -c:a copy -f s16le "$Build\input.pcm"
if ($LASTEXITCODE) { throw "PCM extraction failed" }
& ffmpeg -v error -y -f s16le -ar 48000 -ac 2 -i "$Build\input.pcm" -c:a aac -profile:a aac_low -b:a 256k -f adts "$Build\fixture.aac"
if ($LASTEXITCODE) { throw "Host AAC fixture generation failed" }
& $Exe "$Build\test_aac.mkv" "$Build\fixture.aac" "$Build\input.pcm"
if ($LASTEXITCODE) { throw "Host AAC packet test failed" }
& "$PSScriptRoot\verify_recording.ps1" "$Build\test_aac.mkv" aac
