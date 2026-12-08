param(
    [string]$Python = "python",
    [Parameter(Mandatory=$true)][string]$SourceVideo,
    [string]$Destination = "$PSScriptRoot/portra-reproduced.mp4"
)
$ErrorActionPreference = "Stop"
$SourceVideo = (Resolve-Path -LiteralPath $SourceVideo).Path
Push-Location $PSScriptRoot
try {
    foreach ($script in @("fit.py","evaluate_luts.py","bench.py")) {
        & $Python -s $script
        if ($LASTEXITCODE) { throw "$script failed" }
    }
    & $Python -s video.py $SourceVideo $Destination
    if ($LASTEXITCODE) { throw "Video export failed" }
    & $Python -s verify_video.py $SourceVideo $Destination
    if ($LASTEXITCODE) { throw "Video validation failed" }
} finally {
    Pop-Location
}
