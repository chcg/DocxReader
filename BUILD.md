# Build on Windows x64

Use PowerShell, a local NTFS workspace and the Windows x86_64 distribution of Zig **0.15.2**. Its archive SHA-256 is `3a0ed1e8799a2f8ce2a6e6290a9ff22e6906f8227865911fb7ddedc3cc14cb0c`. The build uses Zig's C/C++ compiler, resource compiler, linker and Windows target libraries. All project headers and miniz sources are vendored. [Zig 0.15.2](https://ziglang.org/download/0.15.2/zig-x86_64-windows-0.15.2.zip)

Extract Zig and, for host tests, a portable Notepad++ 8.9.9.1 x64 distribution. Run these commands from the repository root. Set the two variables to the executables you extracted. The examples assume both parent folders are under `.tools`.

```powershell
$zig = (Resolve-Path '.tools/zig-x86_64-windows-0.15.2/zig.exe').Path
$npp = (Resolve-Path '.tools/npp-8.9.9.1/notepad++.exe').Path
.\build.ps1 -Zig $zig -Tests
.\tests\pe.ps1 -Dll .\build\DocxReader.dll
.\tests\run.ps1
.\tests\run.ps1 -NotepadExe $npp -Mode light
```

Omit `-Tests` to build just the release-mode plugin. Output is `build/DocxReader.dll`. The parser suite generates its own DOCX files. The host test uses a separate portable profile and an isolated Windows desktop. Keep `langs.model.xml` and `stylers.model.xml` alongside the host executable. See [test coverage](docs/TESTING.md).

## Packaging

```powershell
.\release.ps1 -Zig $zig -NotepadExe $npp
.\tests\distribution.ps1
```

The release script builds in a clean staging directory, tests the DLL, verifies each ZIP entry and tests the extracted DLL again. It writes `dist/1.1.1/` and refuses to replace a different existing candidate. The ZIP includes the English documentation and component notices. Its hash covers every file in the archive. Use the manifest accompanying the distribution to identify the exact asset.

For the frozen 1.1.1 build the DLL SHA-256 is `c6403e3c104ad9033c3e82a858b5dbe825a69c9dbc4d202a251215f025fc208f`. Its production inputs are in `src/`, `third_party/` and `build.ps1`.
