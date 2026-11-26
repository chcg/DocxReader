[CmdletBinding()]
param([string]$LegacyHost)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$dist = Join-Path $root 'dist/1.1.1'
$base = 'DocxReader-1.1.1-x64'
$expected = @('DocxReader.dll', "$base-plugins-admin.zip")
$lines = @(Get-Content -LiteralPath "$dist/SHA256SUMS.txt")
if ($lines.Count -ne $expected.Count) { throw 'Incomplete release manifest.' }
for ($i = 0; $i -lt $expected.Count; $i++) {
    $name = $expected[$i]
    $hash = (Get-FileHash -LiteralPath (Join-Path $dist $name)).Hash.ToLowerInvariant()
    if ($lines[$i] -cne "$hash  $name") { throw "Invalid manifest entry for $name." }
}
Add-Type -AssemblyName System.IO.Compression.FileSystem
foreach ($name in $expected[1]) {
    $zip = [IO.Compression.ZipFile]::OpenRead((Join-Path $dist $name))
    try {
        $entry = 'DocxReader.dll'
        $stream = $zip.GetEntry($entry).Open()
        try { $hash = (Get-FileHash -InputStream $stream).Hash } finally { $stream.Dispose() }
        if ($hash -ne (Get-FileHash -LiteralPath "$dist/DocxReader.dll").Hash) { throw 'Packaged DLL mismatch.' }
    } finally { $zip.Dispose() }
}
if ($LegacyHost) {
    if ([version](Get-Item -LiteralPath $LegacyHost).VersionInfo.FileVersion -ge [version]'8.9.9.1') {
        throw 'The regression needs a host older than the release minimum.'
    }
    try {
        # If the version gate regresses, fail before starting a real compiler.
        & "$root/release.ps1" -NotepadExe $LegacyHost -Zig "$root/build/nonexistent-test-compiler.exe"
        throw 'Release accepted a legacy host.'
    } catch {
        if ($_.Exception.Message -ne 'Release validation requires Notepad++ 8.9.9.1 or newer.') { throw }
    }
}
Write-Host 'PASS published package identity and release policy checks'
