# From DOCX to text

`package.cpp` opens a regular local file for reading, checks the ZIP directory and extracts selected XML parts using miniz. Windows XmlLite reads the XML. Relationships locate parts inside the package. External hyperlink destinations may appear in text, but the reader never fetches them.

`document.cpp`, `numbering.cpp` and `rich_text.cpp` resolve styles and lists, then produce preview text, plain text and Markdown. A worker performs extraction. The editor thread fills a separate read-only Scintilla document and keeps track of its source across tab changes and clones.

| Limit | Value |
| --- | --- |
| Input file | 64 MiB |
| ZIP entries | 4,096 |
| XML | 12 MiB per part, 24 MiB total, depth 64 |
| Text | 8 MiB each for preview, TXT and Markdown |
| Open previews | 32 |

Stored and deflated ZIP entries are supported. Encrypted, split and ZIP64 packages are rejected. Local path checks reject reparse points and offline files. A shared work budget also bounds processing, so an input can reach a limit before filling its byte allowance.

Text order follows the XML. Floating shapes appear at their anchors. Chart data comes from the stored cache. Field results can be stale and modern comment threads have limited coverage. Table-style exceptions, vertical merges and visual effects can alter the relationship between visible text in Word and extracted text. The reader does not paginate, recalculate fields or render a Word page.

Normal shutdown with session persistence can restore previews from the original files. A manually saved session or a crash snapshot may omit a detached preview. Exports require local filesystem support for the final rename and disposition operations. NTFS was tested.
