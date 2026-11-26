# DocxReader

Open Word documents directly in Notepad++.

Open a local `.docx` with **Ctrl+O** or drop it into Notepad++. DocxReader automatically turns it into a read-only tab with clean, searchable text. Copy a paragraph, export a table to Markdown, or save the text as UTF-8. No Microsoft Word installation is required. The plugin runs fully offline and collects no telemetry.

## Requirements

| Component | Release coverage |
| --- | --- |
| Windows | Windows 11 x64. Local NTFS was used for export tests. |
| Notepad++ | x64. The release host was 8.9.9.1. Version 8.9.3 received backward-compatibility checks only. |
| Runtime | One native DLL (851 KiB). The ZIP reader is compiled in. Windows supplies the XML reader and other system libraries. |

Extraction runs on a worker thread. On the release test machine, a 6,000-paragraph fixture took about 51 ms to read and write all three text outputs (median of 21 runs, including process startup). Document structure and hardware affect the result.

## Manual installation

1. Download `DocxReader-1.1.1-x64-plugins-admin.zip` and `SHA256SUMS.txt` from the same release. Run `Get-FileHash .\DocxReader-1.1.1-x64-plugins-admin.zip -Algorithm SHA256` in PowerShell and compare the result with the **ZIP** line. The DLL is unsigned. The checksum identifies the file when obtained from a trusted source.
2. Close Notepad++. Under the folder containing `notepad++.exe`, create `plugins\DocxReader`. Extract the **contents** of the ZIP there, including the license files. The resulting path must be `plugins\DocxReader\DocxReader.dll`.
3. Start Notepad++ and check that **Plugins → DocxReader → Open DOCX…** appears. Open a local document and try **Ctrl+F** in the preview.

## Reading and exporting

- **File → Open**, drag and drop, and a DOCX path on the Notepad++ command line all open previews automatically. On these paths Notepad++ reads the original bytes first. The editor may briefly show ZIP data. A large file can consume host memory before the plugin gets control.
- **Plugins → DocxReader → Open DOCX…** checks the open file against the 64 MiB input limit before creating a preview. Use this command for large or unfamiliar files.
- **Reload Document** reads the original again in the same tab. Close all views of a preview, including clones, before editing the original in Word. The plugin holds the source open for reading and Windows blocks writes and replacement while the preview is open.
- **Export as TXT…** and **Export as Markdown…** write a new UTF-8 file without a BOM. Choose an unused filename with the matching extension. Markdown preserves headings, lists, links, tables and notes where the document supplies them.
- **Settings…** controls image placeholders and alt text, headings, tables, headers and footers, notes, metadata, comments and hidden Word text. Reload an open document to apply changes. Metadata, comments and hidden text are omitted by default.

## What comes through

Paragraphs, headings, list labels and table cells follow document order. Images can contribute a placeholder and alt text. Fields use their saved results. Equations can become text expressions, and charts can contribute labels and cached values. The reader accepts ordinary and Strict WordprocessingML DOCX files.

Page layout, fonts, image rendering and embedded Office objects are outside the preview's scope. Merged tables and floating objects can read differently from a Word page. Hidden-text filtering has limits, particularly around complex table styles. Review the actual export before sharing sensitive material. Legacy `.doc`, macro-enabled `.docm`, password-encrypted documents, ZIP64 packages and network paths are unsupported. [Format and resource limits](docs/ARCHITECTURE.md)

## Uninstall

Close Notepad++, remove the `plugins\DocxReader` folder and restart. To reset saved preferences, also remove `DocxReader.ini` from the active Notepad++ plugin configuration directory (normally `%AppData%\Notepad++\plugins\Config` for an installed copy or `plugins\Config` for a portable copy).

## Project

[Build and test](BUILD.md) · [Changes](CHANGELOG.md) · [Contributing](CONTRIBUTING.md) · [Security](SECURITY.md)

DocxReader's own code is licensed under the GNU General Public License, version 3 or later (`GPL-3.0-or-later`). Third-party components retain their respective terms. [License](LICENSE) · [Third-party notices](THIRD_PARTY_NOTICES.md)
