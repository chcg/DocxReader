# Tests

`tests/fixtures.ps1` and `tests/corpus.ps1` create synthetic packages from text and XML. `tests/parser.cpp` checks extraction, formatting options, rejected inputs and export behavior. The runner checks source hashes before and after each run.

`tests/notepad.cpp` drives an isolated Notepad++ instance. The light-mode run covers automatic opening, read-only state, reload, session restoration, clones and export dialogs. `tests/pe.ps1` checks x64, the file version, imports, expected plugin exports and mitigation flags. `tests/distribution.ps1` compares the packaged DLL with the release output and verifies the manifest.

The release host was Windows 11 with Notepad++ 8.9.9.1 x64. Notepad++ 8.9.3 x64 was also exercised for backward compatibility. Other architectures and Windows versions are outside the verified matrix. Plugins Admin installation uses a separate debug-host procedure. [Run the tests](../BUILD.md)
