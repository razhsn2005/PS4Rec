$ErrorActionPreference = "Stop"
$OO     = $env:OO_PS4_TOOLCHAIN
$ROOT   = "D:\Temp\PS4Rec"
$H_SRC  = "$ROOT\hook_prx"
$H_BLD  = "$H_SRC\build"
$BIN    = "$ROOT\bin"
$PS4_IP = "192.168.100.21"

New-Item -ItemType Directory -Force -Path $H_BLD, $BIN | Out-Null

# 1. Update hook_prx log path from /mnt/usb0/recorder.log to /data/recorder.log
Get-ChildItem -Path $H_SRC -Recurse -Include *.c,*.cpp,*.h | ForEach-Object {
    $txt = Get-Content $_.FullName -Raw
    if ($txt -match '/mnt/usb0/recorder\.log') {
        ($txt -replace '/mnt/usb0/recorder\.log', '/data/recorder.log') | Set-Content -Encoding UTF8 $_.FullName
        Write-Host "Updated log path in $($_.Name)"
    }
}

# 2. Compile C and C++ sources in hook_prx (reusing existing GoldHEN SDK .o files in build/)
$FLAGS = @(
    "--target=x86_64-pc-freebsd12-elf",
    "-fPIC", "-funwind-tables", "-O3", "-march=btver2", "-msse4.2",
    "-D__ORBIS__", "-D__PS4__", "-D_LIBCPP_HAS_NO_THREADS",
    "-I$H_SRC\include",
    "-I$H_SRC\source",
    "-I",
    "-I$OO\include",
    "-I$OO\include\c++\v1",
    "-I$ROOT\common"
)

Get-ChildItem -Path $H_SRC -Recurse -Include *.c,*.cpp | ForEach-Object {
    $obj = Join-Path $H_BLD ($_.BaseName + ".o")
    if (-not (Test-Path $obj)) { $obj = Join-Path $H_BLD ($_.Name + ".o") }
    if ($_.Extension -eq ".cpp") {
        & clang++ @FLAGS -std=c++17 -fno-exceptions -fno-rtti -c $_.FullName -o $obj
    } else {
        & clang @FLAGS -std=c11 -c $_.FullName -o $obj
    }
    if ($LASTEXITCODE -ne 0) { throw "Failed compiling $($_.Name)" }
}

$OBJS = Get-ChildItem -Path $H_BLD -Filter *.o | ForEach-Object { $_.FullName }

# 3. Link & create signed FSELF PRX
$ELF_OUT = "$H_BLD\usb_recorder_hook.elf"
$PRX_OUT = "$BIN\usb_recorder_hook.prx"

& ld.lld -m elf_x86_64 -shared --script "$OO\link.x" `
    --eh-frame-hdr `
    -L"$OO\lib" `
    "$OO\lib\crtlib.o" `
    @OBJS `
    -lc -lc++ -lkernel -lSceLibcInternal -lSceVideoOut -lSceAudioOut -lSceSysmodule `
    -o $ELF_OUT
if ($LASTEXITCODE -ne 0) { throw "ld.lld failed for usb_recorder_hook.elf" }

& "$OO\bin\windows\create-fself.exe" "-in=$ELF_OUT" "--lib=$PRX_OUT" --libname="usb_recorder_hook" --paid 0x3800000000000011
if ($LASTEXITCODE -ne 0) { throw "create-fself failed for usb_recorder_hook.prx" }

# 4. Upload hook PRX and trigger daemon_loader.bin on port 9090
curl.exe -T $PRX_OUT "ftp://${PS4_IP}:2121/data/GoldHEN/plugins/usb_recorder_hook.prx"

if (Test-Path "$BIN\daemon_loader.bin") {
    $binBytes = [IO.File]::ReadAllBytes("$BIN\daemon_loader.bin")
    $tc = New-Object System.Net.Sockets.TcpClient($PS4_IP, 9090)
    $ns = $tc.GetStream()
    $ns.Write($binBytes, 0, $binBytes.Length)
    $ns.Flush()
    $tc.Close()
    Write-Host "Sent daemon_loader.bin to ${PS4_IP}:9090"
}
