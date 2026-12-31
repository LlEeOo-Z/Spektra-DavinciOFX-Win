[CmdletBinding()]
param(
    [string]$Source = "",
    [string]$DestinationRoot = "",
    [switch]$VerifyOnly,
    [switch]$VerifyInstalled
)

$ErrorActionPreference = 'Stop'
$bundle = 'SpektraLab.ofx.bundle'
$binary = 'Contents/Win64/SpektraLab.ofx'
$resources = 'Contents/Resources/engine'
$packaged = $MyInvocation.MyCommand.Name -eq 'Install.ps1'
if ($packaged) {
    if ($Source) { throw 'Install.ps1 uses only the bundle beside the manifest.' }
    $Source = Join-Path $PSScriptRoot $bundle
    $manifest = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'BundleSHA256.json') -Encoding UTF8 -Raw | ConvertFrom-Json
} elseif (!$Source) {
    $Source = Join-Path $PSScriptRoot "build\bundle\$bundle"
}

function Get-PlainDirectory([string]$Path) {
    $dir = Get-Item -Force -LiteralPath $Path
    if (!$dir.PSIsContainer -or $dir.PSProvider.Name -ne 'FileSystem') {
        throw "Expected a local directory: $Path"
    }
    for ($node = $dir; $node; $node = $node.Parent) {
        if ($node.LinkType -in @('Junction','SymbolicLink')) {
            throw "Refusing a link or junction: $($node.FullName)"
        }
    }
    return $dir.FullName
}

function Get-BundleFiles([string]$Directory) {
    foreach ($entry in Get-ChildItem -LiteralPath $Directory -Force) {
        if ($entry.LinkType -in @('Junction','SymbolicLink')) {
            throw "Unexpected link in bundle: $($entry.FullName)"
        }
        if ($entry.PSIsContainer) { Get-BundleFiles $entry.FullName }
        else { $entry }
    }
}

function Get-BundleHashes([string]$Directory) {
    $root = Get-PlainDirectory $Directory
    $hashes = @{}
    foreach ($file in Get-BundleFiles $root) {
        $relative = $file.FullName.Substring($root.Length + 1).Replace('\', '/')
        if ($relative -ne $binary -and !$relative.StartsWith("$resources/")) {
            throw "Unexpected bundle file: $relative"
        }
        $hashes.Add($relative, (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash)
    }
    return $hashes
}

function Assert-Bundle([string]$Directory, [hashtable]$Expected) {
    $actual = Get-BundleHashes $Directory
    foreach ($key in $Expected.Keys) {
        if ($actual[$key] -ne $Expected[$key]) { throw "Missing or changed file: $key" }
    }
    if ($actual.Count -ne $Expected.Count) { throw "Extra files in $Directory" }
}

$Source = Get-PlainDirectory $Source
$expected = @{}
if ($packaged) {
    foreach ($entry in $manifest.files) {
        $expected.Add($entry.path, $entry.sha256)
    }
    Assert-Bundle $Source $expected
} else {
    $expected = Get-BundleHashes $Source
}
$required = @($binary, "$resources/spektrafilm_constants.bin", "$resources/profiles/kodak_portra_400.json",
              "$resources/profiles/kodak_portra_endura.json", "$resources/vulkan/spk_iir_df_acc.spv",
              "$resources/vulkan/spk_cctf_decode.spv", "$resources/vulkan/spk_cctf_encode_matrix.spv")
if (($packaged -and $manifest.cuda) -or $expected.ContainsKey("$resources/vulkan/spk_ofx_present.spv")) {
    $required += @("$resources/vulkan/spk_ofx_input.spv", "$resources/vulkan/spk_ofx_present.spv",
                   "$resources/vulkan/spk_iir_df_lines.spv", "$resources/vulkan/spk_fir_tile.spv",
                   "$resources/vulkan/spk_spectral_epilogue.spv", "$resources/vulkan/spk_spectral_tile.spv",
                   "$resources/vulkan/spk_print_highlights.spv")
}
foreach ($key in $required) {
    if (!$expected.ContainsKey($key)) { throw "Incomplete bundle: $key" }
}
Write-Host "Verified $($expected.Count) source files. OFX SHA256 $($expected[$binary])"
if ($VerifyOnly -and !$VerifyInstalled) { return }

# In the ZIP the default is the system-wide OFX directory. A private,
# explicitly named test destination needs only write access to that folder.
if (![Environment]::Is64BitProcess) { throw 'Use 64-bit PowerShell.' }
$common = [Environment]::GetFolderPath([Environment+SpecialFolder]::CommonProgramFiles)
if (!$common) { throw 'Cannot locate Windows Common Files.' }
$standard = Join-Path $common 'OFX\Plugins'
if (!$DestinationRoot) { $DestinationRoot = $standard }
$DestinationRoot = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($DestinationRoot)
if ($VerifyInstalled) {
    Assert-Bundle (Join-Path $DestinationRoot $bundle) $expected
    Write-Host "Installed files match the source."
    return
}

if (Get-Process -Name Resolve -ErrorAction SilentlyContinue) { throw 'Close DaVinci Resolve completely first.' }
if ($DestinationRoot.TrimEnd('\') -eq $standard) {
    $principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
    if (!$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw 'Run the installer from an Administrator PowerShell.'
    }
    [void][IO.Directory]::CreateDirectory($standard)
}

$plugins = Get-PlainDirectory $DestinationRoot
$parent = Split-Path -Parent $plugins
if (!$parent -or $plugins.StartsWith("$Source\", [StringComparison]::OrdinalIgnoreCase) -or $plugins -eq $Source) {
    throw "Invalid destination: $plugins"
}
$target = Join-Path $plugins $bundle
if ($Source -eq $target -or $Source.StartsWith("$target\", [StringComparison]::OrdinalIgnoreCase)) {
    throw 'The source must be outside the installed bundle.'
}
if (Test-Path -LiteralPath $target) { [void](Get-PlainDirectory $target) }
$stage = Join-Path $parent ('SpektraLab-install-' + [guid]::NewGuid().ToString('N'))
$staged = Join-Path $stage $bundle
$backup = $null
New-Item -ItemType Directory -Path $stage -ErrorAction Stop | Out-Null
Copy-Item -LiteralPath $Source -Destination $staged -Recurse
Assert-Bundle $staged $expected
if (Get-Process -Name Resolve -ErrorAction SilentlyContinue) { throw 'Resolve was started during installation.' }
if (Test-Path -LiteralPath $target) {
    if ((Get-PlainDirectory $target) -ne $target) { throw 'Unexpected target directory.' }
    $backup = Join-Path $parent ('SpektraLab-backup-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
    New-Item -ItemType Directory -Path $backup -ErrorAction Stop | Out-Null
    $previous = Join-Path $backup $bundle
    [IO.Directory]::Move($target, $previous)
    Write-Host "Previous bundle: $previous"
}
try {
    [IO.Directory]::Move($staged, $target)
    try {
        Assert-Bundle $target $expected
    } catch {
        [IO.Directory]::Move($target, $staged)
        throw
    }
} catch {
    if ($backup -and !(Test-Path -LiteralPath $target)) { [IO.Directory]::Move($previous, $target) }
    throw
}
# The directory is empty. Never recursively delete a staging or backup tree.
[IO.Directory]::Delete($stage, $false)
Write-Host "Installed and verified $target"
Write-Host 'Open Resolve and search for FilmWeave.'
