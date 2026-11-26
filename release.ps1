[CmdletBinding()]
param(
    [string]$NotepadExe = "$PSScriptRoot/.tools/npp-8.9.9.1/notepad++.exe",
    [string]$Zig = "$PSScriptRoot/.tools/compiler/zig-x86_64-windows-0.15.2/zig.exe",
    [System.Security.Cryptography.X509Certificates.X509Certificate2]$SigningCertificate,
    [switch]$RequireSignature
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$version = [version]'1.1.1.0'
$hostFile = Get-Item -LiteralPath $NotepadExe
if ([version]$hostFile.VersionInfo.FileVersion -lt [version]'8.9.9.1') {
    throw 'Release validation requires Notepad++ 8.9.9.1 or newer.'
}
$buildRoot = (New-Item -ItemType Directory -Force "$PSScriptRoot/build").FullName
$stage = Join-Path $buildRoot ('release-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $stage | Out-Null
try {
    foreach ($entry in 'src','third_party','tests','docs','README.md','BUILD.md','CHANGELOG.md','CONTRIBUTING.md','SECURITY.md','LICENSE','THIRD_PARTY_NOTICES.md','build.ps1') {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot $entry) -Destination $stage -Recurse
    }
    & "$stage/build.ps1" -Zig $Zig -Tests
    $dist = (New-Item -ItemType Directory "$stage/dist").FullName
    $dll = Join-Path $dist 'DocxReader.dll'
    Copy-Item -LiteralPath "$stage/build/DocxReader.dll" -Destination $dll
    if ([version](Get-Item -LiteralPath $dll).VersionInfo.FileVersion -ne $version) { throw 'Wrong release version.' }
    if ($SigningCertificate) {
        $signature = Set-AuthenticodeSignature -LiteralPath $dll -Certificate $SigningCertificate -HashAlgorithm SHA256
        if ($signature.Status -ne 'Valid') { throw "Publisher signature validation failed ($($signature.Status))." }
    }
    if ($RequireSignature -and (Get-AuthenticodeSignature -LiteralPath $dll).Status -ne 'Valid') {
        throw 'A trusted publisher signature was requested.'
    }
    $verified = (Get-FileHash -LiteralPath $dll).Hash
    & "$stage/tests/pe.ps1" -Dll $dll
    & "$stage/tests/run.ps1" -NotepadExe $hostFile.FullName -Dll $dll
    if ((Get-FileHash -LiteralPath $dll).Hash -ne $verified) { throw 'Tested DLL changed.' }
    $base = "DocxReader-$($version.ToString(3))-x64"

    $files = [ordered]@{
        'DocxReader.dll' = 'dist/DocxReader.dll'
        'README.md' = 'README.md'
        'BUILD.md' = 'BUILD.md'
        'CHANGELOG.md' = 'CHANGELOG.md'
        'CONTRIBUTING.md' = 'CONTRIBUTING.md'
        'SECURITY.md' = 'SECURITY.md'
        'LICENSE' = 'LICENSE'
        'THIRD_PARTY_NOTICES.md' = 'THIRD_PARTY_NOTICES.md'
        'docs/ARCHITECTURE.md' = 'docs/ARCHITECTURE.md'
        'docs/THIRD_PARTY.md' = 'docs/THIRD_PARTY.md'
        'docs/TESTING.md' = 'docs/TESTING.md'
        'third_party/npp/LICENSE' = 'third_party/npp/LICENSE'
        'third_party/npp/Scintilla-License.txt' = 'third_party/npp/Scintilla-License.txt'
        'third_party/miniz/LICENSE' = 'third_party/miniz/LICENSE'
    }
    Get-ChildItem -LiteralPath "$stage/third_party/toolchain" -Filter '*.txt' -File |
        Sort-Object Name | ForEach-Object { $files["third_party/toolchain/$($_.Name)"] = "third_party/toolchain/$($_.Name)" }
    foreach ($file in $files.Values) {
        if (!(Test-Path -LiteralPath (Join-Path $stage $file) -PathType Leaf)) { throw "Missing release file $file." }
    }

    function Write-ReleaseZip([string]$Name) {
        $out = [IO.File]::Create((Join-Path $dist $Name))
        try {
            $archive = [IO.Compression.ZipArchive]::new($out, [IO.Compression.ZipArchiveMode]::Create, $true)
            try {
                foreach ($path in $files.Keys) {
                    $entry = $archive.CreateEntry($path, [IO.Compression.CompressionLevel]::Optimal)
                    $entry.LastWriteTime = [DateTimeOffset]::new(2026, 1, 1, 0, 0, 0, [TimeSpan]::Zero)
                    $target = $entry.Open()
                    try {
                        $source = [IO.File]::OpenRead((Join-Path $stage $files[$path]))
                        try { $source.CopyTo($target) } finally { $source.Dispose() }
                    } finally { $target.Dispose() }
                }
            } finally { $archive.Dispose() }
        } finally { $out.Dispose() }
    }

    Write-ReleaseZip "$base-plugins-admin.zip"
    $hashes = foreach ($name in 'DocxReader.dll', "$base-plugins-admin.zip") {
        "$((Get-FileHash -LiteralPath (Join-Path $dist $name)).Hash.ToLowerInvariant())  $name"
    }
    [IO.File]::WriteAllText("$dist/SHA256SUMS.txt", ($hashes -join "`n") + "`n")
    foreach ($name in "$base-plugins-admin.zip") {
        $archive = [IO.Compression.ZipFile]::OpenRead((Join-Path $dist $name))
        try {
            if ($archive.Entries.Count -ne $files.Count) { throw 'Incorrect release contents.' }
            foreach ($path in $files.Keys) {
                $key = $path
                $stream = $archive.GetEntry($key).Open()
                try { $hash = (Get-FileHash -InputStream $stream).Hash } finally { $stream.Dispose() }
                if ($hash -ne (Get-FileHash -LiteralPath (Join-Path $stage $files[$path])).Hash) {
                    throw "Archive content differs from verified input: $key"
                }
            }
            $extracted = Join-Path $stage 'DocxReader.dll'
            [IO.Compression.ZipFileExtensions]::ExtractToFile($archive.GetEntry('DocxReader.dll'), $extracted)
        } finally { $archive.Dispose() }
    }
    & "$stage/tests/pe.ps1" -Dll $extracted
    & "$stage/tests/run.ps1" -NotepadExe $hostFile.FullName -Dll $extracted
    $parent = (New-Item -ItemType Directory -Force "$PSScriptRoot/dist").FullName
    $output = Join-Path $parent $version.ToString(3)
    if ([IO.Directory]::Exists($output)) {
        $published = @(Get-ChildItem -LiteralPath $output -Force | ForEach-Object Name)
        if (Compare-Object $published @('DocxReader.dll', "$base-plugins-admin.zip", 'SHA256SUMS.txt')) {
            throw 'Unexpected contents in the existing candidate directory.'
        }
        foreach ($name in $published) {
            if ((Get-FileHash -LiteralPath "$output/$name").Hash -ne (Get-FileHash -LiteralPath "$dist/$name").Hash) {
                throw "Existing candidate differs: $name"
            }
        }
    } else {
        [IO.Directory]::Move($dist, $output)
    }
    Write-Host "PASS verified release $version $verified"
} finally {
    $owned = Get-Item -LiteralPath $stage
    if ($owned.Parent.FullName -ne $buildRoot -or $owned.Name -notmatch '^release-[0-9a-f]{32}$' -or
        ($owned.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw 'Unexpected release directory.' }
    Remove-Item -LiteralPath $owned.FullName -Recurse -Force
}
