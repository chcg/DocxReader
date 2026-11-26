# Security

## Reporting a vulnerability

Use **Security → Report a vulnerability** on the project's GitHub repository when available. If private reporting is unavailable, open a public issue asking for a private contact channel. Keep sensitive details and sample documents out of that issue.

Include the plugin and Notepad++ versions, Windows version, opening method, observed behavior and expected result. A minimal synthetic document is preferable to a copy of a personal or customer file. State whether the source file, preview or export was affected.

## Handling documents

For large or unfamiliar files use **Plugins → DocxReader → Open DOCX…**. It checks the open file before extraction. Notepad++ handles the first read itself for Ctrl+O, dropped files and startup paths. The plugin parses DOCX locally, caps ZIP/XML processing, disables DTD processing and does not fetch external relationships or execute embedded content.

Hidden Word text is omitted by default. Layout, table styles and visually obscured text can affect what appears in an export. Treat the preview as a reading aid. Inspect exported text separately before sharing it.

The 1.1.1 x64 DLL is unsigned. Compare the release ZIP with the published SHA-256 obtained from a trusted copy of the release record. The hash alone cannot authenticate the publisher.
