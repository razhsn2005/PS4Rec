$ErrorActionPreference = "Stop"

$OO = if ($env:OO_PS4_TOOLCHAIN) { $env:OO_PS4_TOOLCHAIN } else { "D:\Software\OpenOrbis\PS4Toolchain" }
$ROOT = Split-Path -Parent $PSScriptRoot
. "$ROOT\scripts\llvm.ps1"
$BUILD = "$ROOT\build\ps4-daemon"
$BIN   = "$ROOT\bin"
New-Item -ItemType Directory -Force -Path $BUILD, "$BUILD\libyuv", $BIN | Out-Null

$COMMON_FLAGS = @(
    "--target=x86_64-pc-freebsd12-elf",
    "-fPIC", "-funwind-tables", "-O3", "-march=btver2", "-msse4.2",
    "-D__ORBIS__", "-D__PS4__",
    "-I$ROOT\daemon_elf\include",
    "-isystem", "$OO\include\c++\v1",
    "-isystem", "$OO\include",
    "-I$ROOT\common",
    "-I$ROOT\third_party\minih264",
    "-I$ROOT\third_party\libyuv\include"
)

$OBJS = @()

$C_SRCS = @(
    "$ROOT\daemon_elf\source\main.c",
    "$ROOT\daemon_elf\source\recorder_config.c",
    "$ROOT\daemon_elf\source\audio_encoder.c",
    "$ROOT\daemon_elf\source\sony_aac.c",
    "$ROOT\common\mkv_muxer.c",
    "$ROOT\common\ps4_detile.c",
    "$ROOT\third_party\minih264\minih264e.c"
)
foreach ($src in $C_SRCS) {
    $obj = "$BUILD\$([IO.Path]::GetFileName($src)).o"
    Write-Host "[daemon_elf] CC $([IO.Path]::GetFileName($src))"
    & clang @COMMON_FLAGS -std=c11 -c $src -o $obj
    if ($LASTEXITCODE -ne 0) { throw "Failed compiling $src" }
    $OBJS += $obj
}

# C++ video_encoder
$veObj = "$BUILD\video_encoder.cpp.o"
Write-Host "[daemon_elf] CXX video_encoder.cpp"
& clang++ @COMMON_FLAGS -std=c++17 -fno-exceptions -fno-rtti -c "$ROOT\daemon_elf\source\video_encoder.cpp" -o $veObj
if ($LASTEXITCODE -ne 0) { throw "Failed compiling video_encoder.cpp" }
$OBJS += $veObj

$YUV_NAMES = & "$ROOT\scripts\libyuv_sources.ps1"
$BuildScriptTime = (Get-Item $PSCommandPath).LastWriteTime
foreach ($name in $YUV_NAMES) {
    $src = "$ROOT\third_party\libyuv\source\$name"
    $obj = "$BUILD\libyuv\$name.o"
    $objectTime = [IO.File]::GetLastWriteTime($obj)
    if ($objectTime -lt $BuildScriptTime -or $objectTime -lt [IO.File]::GetLastWriteTime($src)) {
        & clang++ @COMMON_FLAGS -std=c++17 -fno-exceptions -fno-rtti -c $src -o $obj
        if ($LASTEXITCODE -ne 0) { throw "Failed compiling $name" }
    }
    $OBJS += $obj
}

# Link ELF
$ELF = "$BUILD\usb_recorder_daemon.elf"
Write-Host "[daemon_elf] LD -> $ELF"
& ld.lld -m elf_x86_64 -pie --script "$OO\link.x" `
    --eh-frame-hdr `
    -L"$OO\lib" `
    "$OO\lib\crt1.o" `
    @OBJS `
    -lc -lc++ -lkernel -lSceLibcInternal -lSceSysmodule `
    -o $ELF
if ($LASTEXITCODE -ne 0) { throw "ld.lld failed" }

# Convert to PS4 FSELF payload
$OUT_ELF = "$BIN\usb_recorder_daemon.elf"
Write-Host "[daemon_elf] FSELF -> $OUT_ELF"
& "$OO\bin\windows\create-fself.exe" "-in=$ELF" "-out=$BUILD\usb_recorder_daemon.oelf" "--eboot=$OUT_ELF" --paid 0x3800000000000011
if ($LASTEXITCODE -ne 0) { throw "create-fself failed" }

Write-Host "[daemon_elf] Built $OUT_ELF successfully."

$PrxElf = "$BUILD\usb_recorder_daemon_prx.elf"
$Prx = "$BIN\usb_recorder_daemon.prx"
$CrtPrx = "$ROOT\build\goldhen\crtprx.o"
if (-not (Test-Path $CrtPrx)) {
    & "$ROOT\scripts\build_goldhen_sdk.ps1"
}
& ld.lld -m elf_x86_64 -pie -e _init --script "$OO\link.x" --eh-frame-hdr `
    -L"$OO\lib" $CrtPrx @OBJS -lc -lc++ -lkernel -lSceLibcInternal -lSceSysmodule -o $PrxElf
if ($LASTEXITCODE -ne 0) { throw "Daemon PRX link failed" }
& "$OO\bin\windows\create-fself.exe" "-in=$PrxElf" "-out=$BUILD\usb_recorder_daemon_prx.oelf" "--lib=$Prx" --paid 0x3800000000000011
if ($LASTEXITCODE -ne 0) { throw "Daemon PRX packaging failed" }
Write-Host "[daemon_elf] Built $Prx successfully."
