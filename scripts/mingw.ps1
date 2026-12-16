function Get-MingwBin {
    if ($env:PS4REC_MINGW_BIN) {
        $bin = $env:PS4REC_MINGW_BIN
    } elseif (Test-Path -LiteralPath 'D:\msys64\ucrt64\bin\gcc.exe' -PathType Leaf) {
        $bin = 'D:\msys64\ucrt64\bin'
    } else {
        $gcc = Get-Command gcc.exe -CommandType Application -ErrorAction SilentlyContinue
        if (!$gcc) { throw 'MinGW GCC was not found. Set PS4REC_MINGW_BIN to the MinGW bin directory.' }
        $bin = Split-Path -Parent $gcc.Source
    }
    if (!(Test-Path -LiteralPath (Join-Path $bin 'gcc.exe') -PathType Leaf)) {
        throw "gcc.exe is missing from '$bin'. Check PS4REC_MINGW_BIN."
    }
    return (Resolve-Path -LiteralPath $bin).Path
}

function Invoke-MingwCompiler {
    param(
        [string]$Compiler,
        [string]$Scratch,
        [string[]]$CompilerArguments
    )
    if (!(Test-Path -LiteralPath $Compiler -PathType Leaf)) {
        throw "Missing MinGW compiler '$Compiler'. Install the MinGW C/C++ toolchain in that directory."
    }
    New-Item -ItemType Directory -Force -Path $Scratch -ErrorAction Stop | Out-Null
    $savedTemp = $env:TMPDIR
    $savedPath = $env:Path
    try {
        $env:TMPDIR = $Scratch
        $env:Path = "$(Split-Path -Parent $Compiler);$savedPath"
        # Capture GCC stderr even under PowerShell profiles that stop on native errors.
        $ErrorActionPreference = 'Continue'
        $PSNativeCommandUseErrorActionPreference = $false
        $diagnostics = & $Compiler @CompilerArguments 2>&1
        $exitCode = $LASTEXITCODE
    } finally {
        $env:TMPDIR = $savedTemp
        $env:Path = $savedPath
    }
    if ($exitCode -ne 0) {
        $detail = $diagnostics -join [Environment]::NewLine
        if (!$detail) { $detail = 'GCC returned no diagnostic output.' }
        $commandLine = $CompilerArguments -join ' '
        throw "'$Compiler' exited with code $exitCode.`nArguments: $commandLine`n$detail"
    }
    if ($diagnostics) { $diagnostics | ForEach-Object { Write-Host ([string]$_) } }
}
