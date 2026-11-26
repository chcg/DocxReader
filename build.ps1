[CmdletBinding()]
param(
    [string]$Zig = "$PSScriptRoot/.tools/compiler/zig-x86_64-windows-0.15.2/zig.exe",
    [switch]$Tests,
    [switch]$UndefinedChecks
)

$ErrorActionPreference = 'Stop'
$Zig = (Get-Command $Zig -CommandType Application).Source
$previousGlobal = $env:ZIG_GLOBAL_CACHE_DIR
$previousLocal = $env:ZIG_LOCAL_CACHE_DIR
$previousLink = $env:_LINK_
Push-Location -LiteralPath $PSScriptRoot

function Invoke-Zig {
    & $Zig @args
    if ($LASTEXITCODE -ne 0) { throw "Zig exited with code $LASTEXITCODE." }
}

try {
    if ((Invoke-Zig version) -ne '0.15.2') { throw 'Use Zig 0.15.2 for this build.' }
    New-Item -ItemType Directory -Force build | Out-Null
    $env:ZIG_GLOBAL_CACHE_DIR = "$PSScriptRoot/build/zig-global"
    $env:ZIG_LOCAL_CACHE_DIR = "$PSScriptRoot/build/zig-local"

    $target = @('-target', 'x86_64-windows-gnu')
    $zipFlags = @('-DMINIZ_NO_ARCHIVE_WRITING_APIS', '-DMINIZ_NO_ZLIB_APIS',
                  '-DMINIZ_NO_STDIO', '-DMINIZ_NO_TIME', '-Ithird_party/miniz')
    $cpp = @('-std=c++20', '-fexperimental-library', '-Os', '-Wall', '-Wextra', '-Wpedantic',
             '-DUNICODE', '-D_UNICODE', '-DWIN32_LEAN_AND_MEAN', '-DNOMINMAX', '-DNDEBUG')
    $instrument = @()
    if ($UndefinedChecks) {
        $instrument = @('-fsanitize=undefined', '-fsanitize-trap=undefined')
        $zipFlags += $instrument
    }
    $objects = @()
    $guard = @()
    if (!$UndefinedChecks) {
        $guard = @('-mguard=cf')
        foreach ($asm in 'guard_dispatch','loadcfg') {
            Invoke-Zig cc @target -DHAS_CFGUARD -c "third_party/toolchain/cfguard/$asm.S" -o "build/$asm.o"
            $objects += "build/$asm.o"
        }
        $zipFlags += $guard
    }
    foreach ($name in 'miniz', 'miniz_tinfl', 'miniz_zip') {
        $object = "build/$name.o"
        Invoke-Zig cc @target -Os -DNDEBUG @zipFlags -c "third_party/miniz/$name.c" -o $object
        $objects += $object
    }
    foreach ($name in 'package', 'numbering', 'rich_text', 'document') {
        $object = "build/$name.o"
        Invoke-Zig c++ @target @cpp @zipFlags -c "src/$name.cpp" -o $object
        $objects += $object
    }

    $link = @('-s', '-Wl,-Brepro') + $guard
    if (!$UndefinedChecks) {
        Invoke-Zig c++ @target @cpp @guard -Ithird_party/npp -c src/plugin.cpp -o build/plugin.o
        Invoke-Zig rc /nologo /fo build/docxreader.res src/docxreader.rc
        $env:_LINK_ = '/guard:cf'
        Invoke-Zig c++ @target -fexperimental-library @link -shared @objects build/plugin.o build/docxreader.res -lntdll -lxmllite -lshlwapi -lole32 -luuid -lshell32 -luser32 -lcomctl32 -o build/DocxReader.dll
        $env:_LINK_ = $previousLink
    }
    if ($Tests -or $UndefinedChecks) {
        Invoke-Zig c++ @target @cpp @zipFlags -Isrc -c tests/parser.cpp -o build/parser-tests.o
        Invoke-Zig c++ @target -fexperimental-library @link -municode @objects build/parser-tests.o -lntdll -lxmllite -lshlwapi -lole32 -o build/parser-tests.exe
        if ($UndefinedChecks) { return }
        Invoke-Zig c++ @target @cpp -Ithird_party/npp -s -municode tests/notepad.cpp -luser32 -lshell32 -lole32 -lcomctl32 -liphlpapi -o build/notepad-tests.exe
    }
}
finally {
    $env:_LINK_ = $previousLink
    $env:ZIG_GLOBAL_CACHE_DIR = $previousGlobal
    $env:ZIG_LOCAL_CACHE_DIR = $previousLocal
    Pop-Location
}
