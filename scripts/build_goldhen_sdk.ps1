$ErrorActionPreference = "Stop"

$Toolchain = if ($env:OO_PS4_TOOLCHAIN) { $env:OO_PS4_TOOLCHAIN } else { "D:\Software\OpenOrbis\PS4Toolchain" }
$GoldHenSdk = if ($env:GOLDHEN_SDK) { $env:GOLDHEN_SDK } else { "D:\Software\OpenOrbis\GoldHEN_Plugins_SDK" }

if (-not (Test-Path "$Toolchain\include\orbis\libkernel.h")) {
    throw "OO_PS4_TOOLCHAIN not found at $Toolchain"
}
if (-not (Test-Path "$GoldHenSdk\source")) {
    throw "GOLDHEN_SDK not found at $GoldHenSdk"
}

. "$PSScriptRoot\llvm.ps1"
$BuildDir = Join-Path $PSScriptRoot "..\build\goldhen"
New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null

$CommonFlags = @(
    "--target=x86_64-pc-freebsd12-elf",
    "-DORBIS=1", "-D__ORBIS__=1", "-DPS4=1", "-DOO=1", "-D__PS4__=1", "-DOOPS4=1", "-D__OOPS4__=1",
    "-D__BSD_VISIBLE=1", "-D_BSD_SOURCE=1",
    "-march=btver2", "-mtune=btver2",
    "-fPIC", "-std=c11",
    "-isysroot", $Toolchain,
    "-isystem", "$Toolchain\include",
    "-I$GoldHenSdk\include"
)

$Objects = @()
Get-ChildItem -Path "$GoldHenSdk\source\*.c" | ForEach-Object {
    $Obj = Join-Path $BuildDir ($_.BaseName + ".o")
    Write-Host "[SDK] Compiling $($_.Name)..."
    & clang @CommonFlags -c $_.FullName -o $Obj
    if ($LASTEXITCODE -ne 0) { throw "Failed compiling $($_.Name)" }
    $Objects += $Obj
}

$CrtObj = Join-Path $BuildDir "crtprx.o"
Write-Host "[SDK] Compiling crtprx.c..."
& clang -target x86_64-pc-linux-gnu -ffreestanding -nostdlib -fno-builtin -fPIC `
    -isysroot $Toolchain -isystem "$Toolchain\include" -I"$GoldHenSdk\include" `
    -c "$GoldHenSdk\crt\crtprx.c" -o $CrtObj
if ($LASTEXITCODE -ne 0) { throw "Failed compiling crtprx.c" }
$Objects += $CrtObj

$LibOut = Join-Path $BuildDir "libGoldHEN_Hook.a"
if (Test-Path $LibOut) { Remove-Item -Force $LibOut }
Write-Host "[SDK] Archiving $LibOut..."
& llvm-ar --format=bsd rcs $LibOut @Objects
if ($LASTEXITCODE -ne 0) { throw "Failed archiving $LibOut" }

Write-Host "[SDK] Built $LibOut successfully."
