$ErrorActionPreference = 'Stop'

# Packs build\out\foo_floatcard.dll into the .fb2k-component layout that
# foobar2000 expects: a plain ZIP with the 32-bit DLL at the root and the
# 64-bit build under x64\.  This component is x64-only, so both entries point
# at the same binary; 32-bit foobar2000 will simply refuse to load it.

$root = Split-Path -Parent $PSScriptRoot
$dll = Join-Path $root 'build\out\foo_floatcard.dll'
$version = '1.3.12'
$dist = Join-Path $root 'dist'
$out = Join-Path $dist "foo_floatcard-$version.fb2k-component"
$sources = @('neo_lyric_bridge.cpp', 'output_switch.cpp')
$buildScript = Join-Path $PSScriptRoot 'build-card.bat'

foreach ($source in $sources) {
    if (-not (Test-Path (Join-Path $root "src\$source"))) { throw "missing source $source" }
    if (-not (Select-String -LiteralPath $buildScript -SimpleMatch $source -Quiet)) {
        throw "build-card.bat does not compile $source"
    }
}

if (-not (Test-Path $dll)) { throw "missing $dll - run build\build-card.bat first" }
New-Item -ItemType Directory -Force -Path $dist | Out-Null
if (Test-Path $out) { Remove-Item $out -Force }

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [System.IO.Compression.ZipFile]::Open($out, 'Create')
try {
    [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
        $zip, $dll, 'foo_floatcard.dll', [System.IO.Compression.CompressionLevel]::Optimal)
    [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
        $zip, $dll, 'x64/foo_floatcard.dll', [System.IO.Compression.CompressionLevel]::Optimal)
} finally {
    $zip.Dispose()
}

$info = Get-Item $out
"packed $($info.FullName) ($([math]::Round($info.Length / 1KB, 1)) KB)"
