$ErrorActionPreference = 'Stop'

# Packs build\out\foo_closetotray.dll into the .fb2k-component layout foobar2000
# expects: a plain ZIP with the DLL at the root and a copy under x64\. The
# component is x64-only, so 32-bit foobar2000 simply refuses to load it.

$root = Split-Path -Parent $PSScriptRoot
$dll = Join-Path $root 'build\out\foo_closetotray.dll'
$version = '1.0.0'
$dist = Join-Path $root 'dist'
$out = Join-Path $dist "foo_closetotray-$version.fb2k-component"

if (-not (Test-Path $dll)) { throw "missing $dll - run build\build-closetotray.bat first" }
New-Item -ItemType Directory -Force -Path $dist | Out-Null
if (Test-Path $out) { Remove-Item $out -Force }

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [System.IO.Compression.ZipFile]::Open($out, 'Create')
try {
    [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
        $zip, $dll, 'foo_closetotray.dll', [System.IO.Compression.CompressionLevel]::Optimal)
    [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
        $zip, $dll, 'x64/foo_closetotray.dll', [System.IO.Compression.CompressionLevel]::Optimal)
} finally {
    $zip.Dispose()
}

$info = Get-Item $out
"packed $($info.FullName) ($([math]::Round($info.Length / 1KB, 1)) KB)"