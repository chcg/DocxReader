# Contributing

Use an issue to report a reproducible problem or discuss a change. For document-reading bugs, describe what Word shows, what appears in the preview, and what the TXT and Markdown exports contain. Include the plugin version, Windows and Notepad++ versions, opening method and relevant settings. Use the private reporting process for security issues. [Security](SECURITY.md)

Keep parsing changes in `src/` and regression cases in `tests/`. Add new cases to the fixture generator with invented text. Running the tests creates the documents locally. Keep personal documents, fixture binaries, generated output and local paths out of commits.

Build the x64 DLL, run the parser suite and exercise affected commands in a disposable portable copy of Notepad++. Describe the behavior change and the tests you ran in the pull request. Preserve upstream notices when updating bundled code. [Build instructions](BUILD.md)
