$ErrorActionPreference = "Stop"

$HookDir = $PSScriptRoot
$RootDir = Split-Path -Parent $HookDir
$Toolchain = if ($env:OO_PS4_TOOLCHAIN) { $env:OO_PS4_TOOLCHAIN } else { "D:\Software\OpenOrbis\PS4Toolchain" }
$GoldHenSdk = if ($env:GOLDHEN_SDK) { $env:GOLDHEN_SDK } else { "D:\Software\OpenOrbis\GoldHEN_Plugins_SDK" }
$env:OO_PS4_TOOLCHAIN = $Toolchain
$env:GOLDHEN_SDK = $GoldHenSdk

. "$RootDir\scripts\llvm.ps1"
$SdkBuild = "$RootDir\build\goldhen"
if (-not (Test-Path "$SdkBuild\libGoldHEN_Hook.a")) {
    & "$RootDir\scripts\build_goldhen_sdk.ps1"
}

$BuildDir = Join-Path $HookDir "build"
$BinDir = Join-Path $RootDir "bin"
New-Item -ItemType Directory -Force -Path $BuildDir, $BinDir | Out-Null

$CommonFlags = @(
    "--target=x86_64-pc-freebsd12-elf",
    "-fPIC", "-funwind-tables", "-O2",
    "-march=btver2", "-mtune=btver2",
    "-D_BSD_SOURCE=1", "-D__BSD_VISIBLE=1",
    "-D__PS4__=1", "-DOO=1", "-D__OPENORBIS__=1", "-D__OOPS4__=1", "-D__FINAL__=1",
    "-Wno-c99-designator",
    "-isysroot", $Toolchain,
    "-isystem", "$Toolchain\include",
    "-I$GoldHenSdk\include",
    "-I$RootDir\common",
    "-I$HookDir\include"
)

$Objects = @()
$CrtObj = "$SdkBuild\crtprx.o"
if (Test-Path $CrtObj) {
    $Objects += $CrtObj
}

$CSources = Get-ChildItem -Path "$HookDir\source\*.c" -ErrorAction SilentlyContinue
$CppSources = Get-ChildItem -Path "$HookDir\source\*.cpp" -ErrorAction SilentlyContinue

if (-not $CSources -and -not $CppSources) {
    Write-Host "[hook_prx] No source files yet; build script ready."
    exit 0
}

foreach ($src in $CSources) {
    $obj = Join-Path $BuildDir ($src.BaseName + ".c.o")
    Write-Host "[hook_prx] CC $($src.Name)"
    & clang @CommonFlags -std=c11 -c $src.FullName -o $obj
    if ($LASTEXITCODE -ne 0) { throw "Compilation failed: $($src.Name)" }
    $Objects += $obj
}

foreach ($src in $CppSources) {
    $obj = Join-Path $BuildDir ($src.BaseName + ".cpp.o")
    Write-Host "[hook_prx] CXX $($src.Name)"
    & clang++ @CommonFlags -std=c++17 -fexceptions -fcxx-exceptions -isystem "$Toolchain\include\c++\v1" -c $src.FullName -o $obj
    if ($LASTEXITCODE -ne 0) { throw "Compilation failed: $($src.Name)" }
    $Objects += $obj
}

$ElfOut = Join-Path $BuildDir "usb_recorder_hook.elf"
$OelfOut = Join-Path $BuildDir "usb_recorder_hook.oelf"
$PrxOut = Join-Path $BinDir "usb_recorder_hook.prx"

Write-Host "[hook_prx] LD -> $ElfOut"
& ld.lld @Objects -o $ElfOut `
    -m elf_x86_64 -pie -e _init `
    --script "$Toolchain\link.x" --eh-frame-hdr `
    -L"$Toolchain\lib" -L"$SdkBuild" `
    -lGoldHEN_Hook -lkernel -lc -lc++ -lSceVideoOut -lSceAudioOut -lSceSysmodule
if ($LASTEXITCODE -ne 0) { throw "Link failed for usb_recorder_hook.elf" }

Write-Host "[hook_prx] FSELF -> $PrxOut"
& "$Toolchain\bin\windows\create-fself.exe" -in="$ElfOut" -out="$OelfOut" --lib="$PrxOut" --paid 0x3800000000000011
if ($LASTEXITCODE -ne 0) { throw "create-fself failed for usb_recorder_hook.prx" }

Write-Host "[hook_prx] Built $PrxOut successfully."
