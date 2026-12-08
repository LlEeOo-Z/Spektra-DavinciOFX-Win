param(
    [string]$Python = "$PSScriptRoot/.venv/Scripts/python.exe",
    [string]$CMake = "cmake"
)
$ErrorActionPreference = "Stop"
if (-not (Get-Command $CMake -ErrorAction SilentlyContinue)) {
    $CMake = "$env:ProgramFiles/Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe"
}
Push-Location $PSScriptRoot
try {
    & $CMake -S . -B build -G "Visual Studio 17 2022" -A x64
    if ($LASTEXITCODE) { throw "CMake configuration failed" }
    & $CMake --build build --config Release --target spektralab_engine_shared -j 8
    if ($LASTEXITCODE) { throw "Oracle build failed" }
    foreach ($script in @("data.py", "train.py", "evaluate.py", "bench.py")) {
        & $Python -s $script
        if ($LASTEXITCODE) { throw "$script failed (exit $LASTEXITCODE)" }
    }
} finally {
    Pop-Location
}
