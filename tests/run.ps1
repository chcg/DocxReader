[CmdletBinding()]
param(
    [string]$NotepadExe,
    [string]$Dll = "$PSScriptRoot/../build/DocxReader.dll",
    [ValidateSet('light', 'dark', 'baseline')]
    [string]$Mode = 'light',
    [switch]$KeepArtifacts
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$run = Join-Path $root ('build/test-' + [guid]::NewGuid().ToString('N'))
$fixtures = Join-Path $run 'generated'
New-Item -ItemType Directory -Force -Path $run | Out-Null
$corpus = Join-Path $run 'corpus'
$junction = Join-Path $corpus 'linked'
try {
    & "$PSScriptRoot/fixtures.ps1" -Directory $fixtures
    & "$PSScriptRoot/fixtures.ps1" -Directory $corpus -RegressionCorpus
    $parentCopy = New-Item -ItemType Directory -Path (Join-Path $corpus 'local-parent')
    Copy-Item -LiteralPath (Join-Path $fixtures 'simple.docx') -Destination $parentCopy.FullName
    New-Item -ItemType Junction -Path $junction -Target $parentCopy.FullName | Out-Null
    $before = Get-ChildItem -LiteralPath $fixtures -Filter '*.docx' -File | Get-FileHash

    & "$root/build/parser-tests.exe" $fixtures "$run/parser-export.txt" $corpus
    if ($LASTEXITCODE) { throw 'Parser tests failed.' }

    if ($NotepadExe) {
        $source = Get-Item -LiteralPath $NotepadExe
        $hostDir = Join-Path $run 'notepad'
        $hostFixtures = Join-Path $run 'fixtures'
        $pluginDir = Join-Path $hostDir 'plugins/DocxReader'
        New-Item -ItemType Directory -Force -Path $pluginDir | Out-Null
        Copy-Item -LiteralPath $fixtures -Destination $hostFixtures -Recurse
        $other = New-Item -ItemType Directory -Path (Join-Path $hostFixtures 'other')
        Copy-Item -LiteralPath (Join-Path $hostFixtures 'simple.docx') -Destination (Join-Path $other.FullName 'structure.DOCX')
        New-Item -ItemType HardLink -Path (Join-Path $other.FullName 'alias.docx') -Target (Join-Path $hostFixtures 'structure.docx') | Out-Null
        $hostBefore = Get-ChildItem -LiteralPath $hostFixtures -Filter '*.docx' -File -Recurse | Get-FileHash
        Copy-Item -LiteralPath $source.FullName -Destination "$hostDir/notepad++.exe"
        foreach ($file in 'langs.model.xml', 'stylers.model.xml') {
            Copy-Item -LiteralPath (Join-Path $source.DirectoryName $file) -Destination $hostDir
        }
        New-Item -ItemType File -Path "$hostDir/doLocalConf.xml" | Out-Null
        New-Item -ItemType File -Path "$hostDir/disableNppAutoUpdate.xml" | Out-Null
        if ($Mode -eq 'dark') {
            $theme = Join-Path $source.DirectoryName 'themes/DarkModeDefault.xml'
            if (Test-Path -LiteralPath $theme) {
                New-Item -ItemType Directory -Path "$hostDir/themes" | Out-Null
                Copy-Item -LiteralPath $theme -Destination "$hostDir/themes"
            }
            $config = '<NotepadPlus><GUIConfigs><GUIConfig name="DarkMode" enable="yes" colorTone="0" enableWindowsMode="no" /></GUIConfigs></NotepadPlus>'
            [IO.File]::WriteAllText("$hostDir/config.xml", $config)
        }
        if ($Mode -ne 'baseline') {
            Copy-Item -LiteralPath $Dll -Destination "$pluginDir/DocxReader.dll"
        }
        if ($Mode -eq 'light') {
            $backup = New-Item -ItemType Directory -Path (Join-Path $hostDir 'backup')
            $recoveryFile = Join-Path $backup.FullName 'simple.docx@2026-11-25_120000'
            [IO.File]::WriteAllText($recoveryFile, 'Unsaved session recovery text')
            $recovery = [xml]'<NotepadPlus><Session activeView="0"><mainView activeIndex="0"><File lang="None (Normal Text)" encoding="-1" /></mainView><subView activeIndex="0" /></Session></NotepadPlus>'
            $entry = $recovery.SelectSingleNode('//File')
            $entry.SetAttribute('filename', (Join-Path $hostFixtures 'simple.docx'))
            $entry.SetAttribute('backupFilePath', $recoveryFile)
            $stamp = (Get-Item -LiteralPath (Join-Path $hostFixtures 'simple.docx')).LastWriteTimeUtc.ToFileTimeUtc()
            $entry.SetAttribute('originalFileLastModifTimestamp', [string]($stamp -band 0xffffffffL))
            $entry.SetAttribute('originalFileLastModifTimestampHigh', [string]($stamp -shr 32))
            $recovery.Save((Join-Path $hostDir 'recovery-session.xml'))
        }
        Write-Host "Notepad++ $($source.VersionInfo.FileVersion), $Mode mode"
        & "$root/build/notepad-tests.exe" "$hostDir/notepad++.exe" $hostFixtures $Mode
        if ($LASTEXITCODE) { throw "Notepad++ tests failed. Test files: $run" }
        if ($Mode -ne 'baseline' -and
            (Get-Content -LiteralPath "$hostDir/plugins/Config/DocxReader.ini" -Raw) -notmatch 'ShowImageAlt=1') {
            throw 'Plugin settings were not saved to the portable plugin configuration directory.'
        }
        $hostAfter = Get-ChildItem -LiteralPath $hostFixtures -Filter '*.docx' -File -Recurse | Get-FileHash
        if (Compare-Object $hostBefore $hostAfter -Property Path, Hash) { throw 'A GUI source DOCX changed.' }
    }

    $after = Get-ChildItem -LiteralPath $fixtures -Filter '*.docx' -File | Get-FileHash
    if (Compare-Object $before $after -Property Path, Hash) { throw 'A source DOCX changed.' }
    Write-Host "PASS SHA-256 of all $($after.Count) source DOCX files unchanged"
} finally {
    if ([IO.Directory]::Exists($junction)) { [IO.Directory]::Delete($junction, $false) }
    if (!$KeepArtifacts) {
        $buildRoot = (Resolve-Path -LiteralPath "$root/build").Path
        $owned = Get-Item -LiteralPath $run
        if ($owned.Parent.FullName -ne $buildRoot -or $owned.Name -notmatch '^test-[0-9a-f]{32}$' -or
            ($owned.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw 'Unexpected test directory.' }
        Remove-Item -LiteralPath $owned.FullName -Recurse -Force
        if (Test-Path -LiteralPath $run) { throw 'Test directory cleanup failed.' }
    }
}
