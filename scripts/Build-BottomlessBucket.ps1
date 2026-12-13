param(
    [string]$GamePath = 'C:\Program Files (x86)\Steam\steamapps\common\Dirt Town',
    [string]$ZigPath = 'zig',
    # Also write build\bottomless_bucket-<version>.zip containing only mods\bottomless_bucket\...
    [switch]$Zip
)

$ErrorActionPreference = 'Stop'
$sdk = Join-Path $GamePath 'mods\mod_loader\sdk'
if (-not (Test-Path -LiteralPath (Join-Path $sdk 'modloader.h') -PathType Leaf)) {
    throw "Dirt Town Mod Loader SDK header not found under $sdk"
}

$projectRoot = Split-Path -Parent $PSScriptRoot
$mod = Join-Path $projectRoot 'mod\bottomless_bucket'
$build = Join-Path $projectRoot 'build'
$package = Join-Path $build 'bottomless_bucket'
New-Item -ItemType Directory -Path $package -Force | Out-Null

$dll = Join-Path $build 'bottomless_bucket.dll'
$sources = 'bottomless_bucket.c', 'refill.c', 'debug.c', 'pad.c', 'scan.c', 'settings_cleanup.c' | ForEach-Object { Join-Path $mod $_ }
$previousLocalCache = $env:ZIG_LOCAL_CACHE_DIR
$previousGlobalCache = $env:ZIG_GLOBAL_CACHE_DIR
try {
    $env:ZIG_LOCAL_CACHE_DIR = Join-Path $build 'zig-cache'
    $env:ZIG_GLOBAL_CACHE_DIR = Join-Path $build 'zig-global-cache'
    & $ZigPath cc -target x86_64-windows-gnu -std=c17 -Wall -Wextra -Werror -O2 -s -shared `
        -I $sdk @sources -o $dll
} finally {
    $env:ZIG_LOCAL_CACHE_DIR = $previousLocalCache
    $env:ZIG_GLOBAL_CACHE_DIR = $previousGlobalCache
}
if ($LASTEXITCODE -ne 0) {
    throw "Zig failed to build Bottomless Bucket (exit $LASTEXITCODE)"
}
$version = (Select-String -LiteralPath (Join-Path $mod 'mod.toml') -Pattern '^version\s*=\s*"([^"]+)"').Matches[0].Groups[1].Value
$readmeMd = Join-Path $mod 'README.md'
$readmeTitle = Get-Content -LiteralPath $readmeMd -TotalCount 1
if ($readmeTitle -ne "# Bottomless Bucket $version") {
    throw "README.md title '$readmeTitle' does not match mod.toml version $version"
}
# The zip ships a plain-text README.txt made from README.md (the .md stays the source, for GitHub and Nexus).
$readmeTxt = Join-Path $package 'README.txt'
& (Join-Path $PSScriptRoot 'ConvertTo-PlainReadme.ps1') -Path $readmeMd -Destination $readmeTxt
# The MIT licence asks for its notice in every copy, so it rides at the end of README.txt.
$license = ([IO.File]::ReadAllText((Join-Path $projectRoot 'LICENSE')) -replace "`r`n", "`n").TrimEnd() -replace "`n", "`r`n"
[IO.File]::AppendAllText($readmeTxt, "`r`nLicence`r`n-------`r`n`r`n$license`r`n", (New-Object Text.UTF8Encoding $false))
$stale = Join-Path $package 'README.md'
if (Test-Path -LiteralPath $stale) {
    Remove-Item -LiteralPath $stale -Force
}
Copy-Item -LiteralPath $dll, (Join-Path $mod 'mod.toml') -Destination $package
$shipped = $dll, (Join-Path $mod 'mod.toml'), $readmeTxt
Write-Output "Built loader package: $package"

if ($Zip) {
    $archive = Join-Path $build "bottomless_bucket-$version.zip"
    if (Test-Path -LiteralPath $archive) {
        Remove-Item -LiteralPath $archive -Force
    }
    # Write entries directly: Compress-Archive in Windows PowerShell 5.1 stores '\' separators, which zip forbids.
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $zipFile = [System.IO.Compression.ZipFile]::Open($archive, [System.IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($file in $shipped) {
            $entry = 'mods/bottomless_bucket/' + (Split-Path -Leaf $file)
            [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $zipFile, $file, $entry, [System.IO.Compression.CompressionLevel]::Optimal) | Out-Null
        }
    } finally {
        $zipFile.Dispose()
    }
    Write-Output "Release zip: $archive"
}
