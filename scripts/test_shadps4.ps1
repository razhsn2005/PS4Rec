# CLI smoke test of the PS4 daemon using a private, firmware-free emulator profile.
$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$Build = "$Root\build\shad-cli"
$Run = Join-Path $Build ([DateTime]::Now.ToString('yyyyMMdd-HHmmss-fff'))
$App = "$Build\app"
. "$PSScriptRoot\mingw.ps1"
$CompilerBin = Get-MingwBin
Write-Host "MinGW toolchain $CompilerBin"
New-Item -ItemType Directory -Force -Path $App, "$App\sce_sys", "$Build\user", $Run | Out-Null
foreach ($userId in 1000..1003) {
    foreach ($folder in 'savedata', 'trophy', 'inputs') {
        New-Item -ItemType Directory -Force -Path "$Build\user\home\$userId\$folder" | Out-Null
    }
}
Copy-Item -LiteralPath "$Root\shad\shadPS4.exe" -Destination "$Build\shadPS4.exe" -Force
Copy-Item -LiteralPath "$Root\daemon_elf\pkg\sce_sys\param.sfo" -Destination "$App\sce_sys\param.sfo" -Force
Copy-Item -LiteralPath "$Root\bin\usb_recorder_daemon.elf" -Destination "$App\eboot.bin" -Force
$Feeder = "$Run\feed.exe"
Invoke-MingwCompiler "$CompilerBin\gcc.exe" "$Run\tmp" @('-O2', "-I$Root\common", "$Root\tests\shad_feed.c", '-o', $Feeder)

function Invoke-RecorderCase([string]$Name, [string]$Config, [string]$ExpectedError, [switch]$NoUsb) {
    $caseDir = "$Run\$Name"
    New-Item -ItemType Directory -Path "$caseDir\usb", "$caseDir\data" -Force | Out-Null
    if ($Config) {
        Set-Content -LiteralPath "$caseDir\data\ps4rec.ini" -Value $Config -Encoding ascii
    }
    $arguments = '-f false -g "{0}\eboot.bin" --mount "{1}\data" /data' -f $App, $caseDir
    # shadPS4 otherwise supplies its own writable /mnt/usb0.
    $usbRoot = if ($NoUsb) { "$caseDir\usb\absent" } else { "$caseDir\usb" }
    $arguments += ' --mount "{0}" /mnt/usb0' -f $usbRoot
    $proc = Start-Process -FilePath "$Build\shadPS4.exe" -ArgumentList $arguments -WorkingDirectory $Build -WindowStyle Hidden -PassThru -RedirectStandardOutput "$caseDir\stdout.log" -RedirectStandardError "$caseDir\stderr.log"
    try {
        if (!$ExpectedError) {
            $ring = "$caseDir\data\ps4_usb_rec_shm.bin"
            $ready = $false
            for ($i = 0; $i -lt 200 -and !$proc.HasExited; ++$i) {
                if (Test-Path -LiteralPath $ring) {
                    & $Feeder $ring
                    if (!$LASTEXITCODE) {
                        $ready = $true
                        break
                    }
                    if ($LASTEXITCODE -ne 2) { throw "Feeder failed ($LASTEXITCODE) in $caseDir" }
                }
                Start-Sleep -Milliseconds 100
            }
            if (!$ready) { throw "Recorder failed to become ready in $caseDir" }
        }
        if (!$proc.WaitForExit(20000)) { throw "Emulator timed out in $caseDir" }
    } finally {
        if (!$proc.HasExited) { $proc.Kill() }
        $proc.Dispose()
    }

    $log = Get-Content -LiteralPath "$caseDir\data\ps4rec_daemon.log" -Raw
    if ($NoUsb) {
        if ($log -notmatch 'stat /mnt/usb0=0x[0-9a-f]{8} .*open /mnt/usb0/daemon.log=0x') {
            throw "Missing USB diagnostics in $caseDir"
        }
    } elseif ($log -ne (Get-Content -LiteralPath "$caseDir\usb\daemon.log" -Raw)) {
        throw "The two daemon logs differ in $caseDir"
    }
    $output = @(Get-ChildItem -LiteralPath "$caseDir\usb", "$caseDir\data" -Filter '*.mkv')
    if ($ExpectedError) {
        if ($output.Count -or $log -notmatch $ExpectedError) { throw "Unexpected result in $caseDir" }
        Write-Host "$Name rejected before file creation"
    } else {
        if ($output.Count -ne 1 -or $log -notmatch 'closed .*vid=120 aud=240 drop_v=0 drop_a=0') {
            throw "Recording or drain failed in $caseDir"
        }
        & "$PSScriptRoot\verify_recording.ps1" $output[0].FullName pcm_s16le
    }
}

Invoke-RecorderCase 'no-usb' '' 'ERROR: sceKernelOpen\(/mnt/usb0/capture.mkv, exclusive\) failed 0x[0-9a-f]{8}' -NoUsb
Invoke-RecorderCase 'default' '' ''
Invoke-RecorderCase 'vce' "[video]`nencoder=VCE" 'ERROR: VCE unavailable'
# 1024 is a test input for the missing-module case, never a Sony preset.
Invoke-RecorderCase 'aac' "[audio]`ncodec=AAC`naac_delay_samples=1024" 'ERROR: .*M4aacEnc'
Write-Host "CLI results in $Run"
