# Prefer an installed LLVM. The Windows NDK also ships the cross-target tools.
if (-not (Get-Command clang -ErrorAction SilentlyContinue)) {
    $ndk = Get-ChildItem 'D:\Software\Android\SDK\ndk' -Directory -ErrorAction SilentlyContinue |
        Sort-Object Name -Descending |
        Where-Object { Test-Path "$($_.FullName)\toolchains\llvm\prebuilt\windows-x86_64\bin\clang.exe" } |
        Select-Object -First 1
    if (-not $ndk) { throw 'LLVM is required for PS4 builds. Add its bin directory to PATH.' }
    $env:Path = "$($ndk.FullName)\toolchains\llvm\prebuilt\windows-x86_64\bin;$env:Path"
}
