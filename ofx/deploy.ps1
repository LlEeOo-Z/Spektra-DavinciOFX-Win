[CmdletBinding()]
param(
    [string]$Source = "",
    [string]$DestinationRoot = ""
)

$ErrorActionPreference = "Stop"

# Resolve paths after parameter binding. Windows PowerShell 5 can evaluate
# parameter defaults before script and environment variables are available.
if ([string]::IsNullOrWhiteSpace($Source)) {
    $scriptDirectory = Split-Path -Parent $MyInvocation.MyCommand.Definition
    if ([string]::IsNullOrWhiteSpace($scriptDirectory)) {
        throw "Cannot determine the deployment script directory."
    }
    $Source = Join-Path $scriptDirectory "build\bundle\SpektraLab.ofx.bundle"
}
if ([string]::IsNullOrWhiteSpace($DestinationRoot)) {
    $programFiles = [Environment]::GetFolderPath([Environment+SpecialFolder]::ProgramFiles)
    if ([string]::IsNullOrWhiteSpace($programFiles)) {
        throw "Cannot locate Program Files; pass -DestinationRoot explicitly."
    }
    $DestinationRoot = Join-Path $programFiles "Common Files\OFX\Plugins"
}

# This script deliberately does not self-elevate. Run it from an Administrator
# PowerShell after reviewing the source and destination above.
$principal = New-Object Security.Principal.WindowsPrincipal(
    [Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw "Run this script from an Administrator PowerShell."
}
if (Get-Process -Name Resolve -ErrorAction SilentlyContinue) {
    throw "Fully close DaVinci Resolve before deploying the plugin."
}
if (-not (Test-Path -LiteralPath $Source -PathType Container)) {
    throw "OFX bundle not found: $Source. Build the ofx/ Release target first."
}
if (-not (Test-Path -LiteralPath $DestinationRoot -PathType Container)) {
    throw "Resolve OFX directory not found: $DestinationRoot"
}

Copy-Item -LiteralPath $Source -Destination $DestinationRoot -Recurse -Force
$binary = Join-Path $DestinationRoot "SpektraLab.ofx.bundle\Contents\Win64\SpektraLab.ofx"
$resources = Join-Path $DestinationRoot "SpektraLab.ofx.bundle\Contents\Resources\engine\profiles"
if (-not (Test-Path -LiteralPath $binary -PathType Leaf)) {
    throw "Deployed OFX binary not found: $binary"
}
if (-not (Test-Path -LiteralPath $resources -PathType Container)) {
    throw "Deployed engine resources not found: $resources"
}
$sourceBinary = Join-Path $Source "Contents\Win64\SpektraLab.ofx"
if ((Get-FileHash -LiteralPath $sourceBinary -Algorithm SHA256).Hash -ne
    (Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash) {
    throw "Deployed OFX binary does not match the source bundle."
}
Get-Item -LiteralPath $binary | Select-Object FullName, Length, LastWriteTime
Write-Host "Deployment complete. Fully restart Resolve, then add SpektraLab Film."
