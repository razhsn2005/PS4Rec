param(
    [ValidateSet("all", "sdk", "hook", "daemon", "test")]
    [string]$Target = "all"
)

$ErrorActionPreference = "Stop"
$Root = $PSScriptRoot

if ($Target -eq "test") {
    & "$Root\scripts\test_mingw.ps1"
    return
}

if ($Target -eq "all" -or $Target -eq "sdk") {
    & "$Root\scripts\build_goldhen_sdk.ps1"
}
if ($Target -eq "all" -or $Target -eq "hook") {
    & "$Root\hook_prx\build.ps1"
}
if ($Target -eq "all" -or $Target -eq "daemon") {
    & "$Root\daemon_elf\build.ps1"
}
