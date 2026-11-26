[CmdletBinding()]
param([string]$Dll = "$PSScriptRoot/../dist/1.1.1/DocxReader.dll")

$ErrorActionPreference = 'Stop'
$name = (Get-Item -LiteralPath $Dll).FullName
$bytes = [IO.File]::ReadAllBytes($name)
$pe = [BitConverter]::ToInt32($bytes, 0x3c)
$opt = $pe + 24
if ([BitConverter]::ToUInt32($bytes, $pe) -ne 0x4550 -or
    [BitConverter]::ToUInt16($bytes, $pe + 4) -ne 0x8664 -or
    [BitConverter]::ToUInt16($bytes, $opt) -ne 0x20b -or
    -not ([BitConverter]::ToUInt16($bytes, $pe + 22) -band 0x2000)) {
    throw 'The build is not an x64 PE DLL.'
}
$flags = [BitConverter]::ToUInt16($bytes, $opt + 70)
if (($flags -band 0x0160) -ne 0x0160) { throw 'Missing ASLR, high-entropy VA or NX compatibility.' }
$sections = $opt + [BitConverter]::ToUInt16($bytes, $pe + 20)
$count = [BitConverter]::ToUInt16($bytes, $pe + 6)

function To-Offset([uint32]$Address) {
    for ($section = $sections; $section -lt $sections + 40 * $count; $section += 40) {
        $start = [BitConverter]::ToUInt32($bytes, $section + 12)
        $size = [BitConverter]::ToUInt32($bytes, $section + 16)
        if ($Address -ge $start -and $Address -lt ($start + $size)) {
            return [int]([BitConverter]::ToUInt32($bytes, $section + 20) + $Address - $start)
        }
    }
    throw "Unexpected PE virtual address $Address."
}

function Read-PeName([int]$Offset) {
    $end = [Array]::IndexOf($bytes, [byte]0, $Offset)
    if ($end -lt $Offset) { throw 'Unterminated PE name.' }
    [Text.Encoding]::ASCII.GetString($bytes, $Offset, $end - $Offset)
}

$loadConfig = To-Offset ([BitConverter]::ToUInt32($bytes, $opt + 112 + 8 * 10))
if (!($flags -band 0x4000) -or [BitConverter]::ToUInt32($bytes, $loadConfig) -lt 148 -or
    ([BitConverter]::ToUInt32($bytes, $loadConfig + 144) -band 0x500) -ne 0x500) { throw 'Missing CFG instrumentation.' }
foreach ($offset in 112,120,128,136) {
    if (![BitConverter]::ToUInt64($bytes, $loadConfig + $offset)) { throw "Missing CFG load configuration field $offset." }
}
$export = To-Offset ([BitConverter]::ToUInt32($bytes, $opt + 112))
$exportCount = [BitConverter]::ToUInt32($bytes, $export + 24)
$exportNames = To-Offset ([BitConverter]::ToUInt32($bytes, $export + 32))
$exports = for ($i = 0; $i -lt $exportCount; $i++) {
    Read-PeName (To-Offset ([BitConverter]::ToUInt32($bytes, $exportNames + 4 * $i)))
}
if (Compare-Object @('beNotified', 'getFuncsArray', 'getName', 'isUnicode', 'messageProc', 'setInfo') $exports -CaseSensitive) {
    throw 'The Notepad++ plugin exports are incorrect.'
}

$entry = To-Offset ([BitConverter]::ToUInt32($bytes, $opt + 120))
$imports = while ($address = [BitConverter]::ToUInt32($bytes, $entry + 12)) {
    Read-PeName (To-Offset $address)
    $entry += 20
}
foreach ($imported in $imports) {
    if ($imported -notmatch '^(kernel32|ntdll|comctl32|msvcrt|ole32|shell32|user32|shlwapi|xmllite|ucrtbase|api-ms-win-crt-[a-z0-9-]+)\.dll$') {
        throw "Unexpected imported DLL $imported."
    }
}
if ((Get-Item -LiteralPath $name).VersionInfo.FileVersion -ne '1.1.1.0') { throw 'Missing DLL version.' }
Write-Host "PASS PE32+ x64, ASLR/NX/CFG, version 1.1.1.0 and six plugin exports"
Write-Host "PASS system imports only ($($imports -join ', '))"
Write-Host "$($bytes.Length) bytes, SHA-256 $((Get-FileHash -LiteralPath $name).Hash)"
