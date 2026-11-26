[CmdletBinding()]
param([string]$Directory = "$PSScriptRoot/fixtures", [switch]$RegressionCorpus)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
$utf8 = [System.Text.UTF8Encoding]::new($false)
$Directory = [IO.Path]::GetFullPath($Directory)
New-Item -ItemType Directory -Force -Path $Directory | Out-Null

$w = 'http://schemas.openxmlformats.org/wordprocessingml/2006/main'
$r = 'http://schemas.openxmlformats.org/officeDocument/2006/relationships'
$pkg = 'http://schemas.openxmlformats.org/package/2006/relationships'
$types = 'http://schemas.openxmlformats.org/package/2006/content-types'
$docType = 'application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml'
$ns = "xmlns:w='$w' xmlns:r='$r'"

function Write-Zip($Name, $Entries) {
    $file = [IO.File]::Create((Join-Path $Directory $Name))
    try {
        $zip = [IO.Compression.ZipArchive]::new($file, [IO.Compression.ZipArchiveMode]::Create, $true)
        try {
            foreach ($key in $Entries.Keys) {
                $entry = $zip.CreateEntry($key, [IO.Compression.CompressionLevel]::Optimal)
                $entry.LastWriteTime = [DateTimeOffset]::new(2026, 1, 1, 0, 0, 0, [TimeSpan]::Zero)
                $stream = $entry.Open()
                try {
                    $value = $Entries[$key]
                    $bytes = if ($value -is [byte[]]) { $value } else { $utf8.GetBytes($value) }
                    $stream.Write($bytes, 0, $bytes.Length)
                } finally { $stream.Dispose() }
            }
        } finally { $zip.Dispose() }
    } finally { $file.Dispose() }
}

function Word-Document($Body) { "<w:document $ns><w:body>$Body</w:body></w:document>" }
function Word-Paragraph($Text) { "<w:p><w:r><w:t>$Text</w:t></w:r></w:p>" }

function Docx-Entries($Xml, $MainPath = 'word/document.xml', $ExtraTypes = '', $ExtraRoot = '') {
    [ordered]@{
        '[Content_Types].xml' = "<Types xmlns='$types'><Default Extension='rels' ContentType='application/vnd.openxmlformats-package.relationships+xml'/><Default Extension='xml' ContentType='application/xml'/><Default Extension='png' ContentType='image/png'/><Override PartName='/$MainPath' ContentType='$docType'/>$ExtraTypes</Types>"
        '_rels/.rels' = "<Relationships xmlns='$pkg'><Relationship Id='main' Type='$r/officeDocument' Target='$MainPath'/>$ExtraRoot</Relationships>"
        $MainPath = $Xml
    }
}

if ($RegressionCorpus) {
    . "$PSScriptRoot/corpus.ps1"
    return
}

Write-Zip 'simple.docx' (Docx-Entries (Word-Document (Word-Paragraph 'Hello from DocxReader.')))
Write-Zip 'empty.docx' (Docx-Entries (Word-Document '<w:p/><w:sectPr/>'))
$czech = "P$([char]0x0159)$([char]0x00ED)li$([char]0x0161) $([char]0x017E)lu$([char]0x0165)ou$([char]0x010D)k$([char]0x00FD) k$([char]0x016F)$([char]0x0148) $([char]::ConvertFromUtf32(0x1F40E))"
$unicodeName = "$([char]0x010C)esk$([char]0x00FD) dokument.docx"
Write-Zip $unicodeName (Docx-Entries (Word-Document (Word-Paragraph $czech)))
$large = [Text.StringBuilder]::new()
for ($i = 0; $i -lt 6000; $i++) {
    [void]$large.Append((Word-Paragraph ("Line {0:D4} {1}" -f $i, ('abcde ' * 30))))
}
Write-Zip 'large.docx' (Docx-Entries (Word-Document $large.ToString()))

$body = @'
<w:p><w:pPr><w:pStyle w:val='CustomTitle'/></w:pPr><w:r><w:t>A heading</w:t></w:r></w:p>
<w:p><w:pPr><w:numPr><w:ilvl w:val='0'/><w:numId w:val='5'/></w:numPr></w:pPr><w:r><w:t>Outer one</w:t></w:r></w:p>
<w:p><w:pPr><w:numPr><w:ilvl w:val='1'/><w:numId w:val='5'/></w:numPr></w:pPr><w:r><w:t>Inner one</w:t></w:r></w:p>
<w:p><w:pPr><w:numPr><w:ilvl w:val='0'/><w:numId w:val='5'/></w:numPr></w:pPr><w:r><w:t>Outer two</w:t></w:r></w:p>
<w:p><w:pPr><w:numPr><w:ilvl w:val='1'/><w:numId w:val='5'/></w:numPr></w:pPr><w:r><w:t>Inner two</w:t></w:r></w:p>
<w:p><w:pPr><w:pStyle w:val='BulletStyle'/></w:pPr><w:r><w:t>Bullet</w:t></w:r></w:p>
<w:p><w:r><w:t>Before image</w:t></w:r></w:p>
<w:p><w:r><w:t xml:space='preserve'>Left </w:t><w:drawing><wp:inline xmlns:wp='http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing'><wp:extent cx='100000' cy='100000'/><wp:docPr id='1' name='Picture 1' descr='Alternative text'/><a:graphic xmlns:a='http://schemas.openxmlformats.org/drawingml/2006/main'><a:graphicData uri='http://schemas.openxmlformats.org/drawingml/2006/picture'><pic:pic xmlns:pic='http://schemas.openxmlformats.org/drawingml/2006/picture'><pic:nvPicPr><pic:cNvPr id='0' name='original.png'/><pic:cNvPicPr/></pic:nvPicPr><pic:blipFill><a:blip r:embed='img'/><a:stretch><a:fillRect/></a:stretch></pic:blipFill><pic:spPr><a:prstGeom prst='rect'><a:avLst/></a:prstGeom></pic:spPr></pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing><w:t xml:space='preserve'> right</w:t></w:r></w:p>
<w:tbl><w:tblPr/><w:tblGrid><w:gridCol w:w='3000'/><w:gridCol w:w='3000'/></w:tblGrid><w:tr><w:tc><w:p><w:r><w:t>Column A</w:t></w:r></w:p></w:tc><w:tc><w:p><w:r><w:t>Column B</w:t></w:r></w:p></w:tc></w:tr><w:tr><w:tc><w:p><w:r><w:t>one|two</w:t></w:r></w:p></w:tc><w:tc><w:p><w:r><w:t>three</w:t></w:r></w:p><w:p><w:r><w:t>four</w:t></w:r></w:p></w:tc></w:tr></w:tbl>
<w:p><w:r><w:t xml:space='preserve'>After table </w:t></w:r><w:hyperlink r:id='web'><w:r><w:t>Example</w:t></w:r></w:hyperlink><w:r><w:br/><w:t>Next line</w:t><w:br w:type='page'/><w:t>Next page</w:t><w:footnoteReference w:id='7'/><w:tab/><w:t>&lt;img src=&quot;https://example.test/i.png&quot;&gt;</w:t></w:r><w:commentRangeStart w:id='12'/><w:r><w:t>Commented</w:t></w:r><w:commentRangeEnd w:id='12'/><w:r><w:commentReference w:id='12'/></w:r></w:p>
<w:p><w:fldSimple w:instr=' HYPERLINK \l "bookmark" '><w:r><w:t>Bookmark</w:t></w:r></w:fldSimple><w:r><w:t xml:space='preserve'> then </w:t><w:fldChar w:fldCharType='begin'/></w:r><w:r><w:instrText xml:space='preserve'> HYPERLINK "https://example.test/field" </w:instrText><w:fldChar w:fldCharType='separate'/></w:r><w:r><w:t>Field link</w:t><w:fldChar w:fldCharType='end'/></w:r></w:p>
<w:sectPr><w:headerReference w:type='default' r:id='header'/><w:footerReference w:type='default' r:id='footer'/></w:sectPr>
'@
$moreTypes = ''
$moreRelations = ''
$mainParts = [ordered]@{
    styles = @"
<w:styles $ns><w:style w:type='paragraph' w:styleId='BaseTitle'><w:pPr><w:outlineLvl w:val='1'/></w:pPr></w:style><w:style w:type='paragraph' w:styleId='CustomTitle'><w:basedOn w:val='BaseTitle'/></w:style><w:style w:type='paragraph' w:styleId='BulletStyle'><w:pPr><w:numPr><w:numId w:val='6'/></w:numPr></w:pPr></w:style></w:styles>
"@
    numbering = @"
<w:numbering $ns><w:abstractNum w:abstractNumId='1'><w:lvl w:ilvl='0'><w:start w:val='1'/><w:numFmt w:val='decimal'/><w:lvlText w:val='%1.'/></w:lvl><w:lvl w:ilvl='1'><w:start w:val='1'/><w:numFmt w:val='lowerLetter'/><w:lvlText w:val='%1.%2)'/></w:lvl></w:abstractNum><w:abstractNum w:abstractNumId='2'><w:lvl w:ilvl='0'><w:numFmt w:val='bullet'/></w:lvl></w:abstractNum><w:num w:numId='5'><w:abstractNumId w:val='1'/><w:lvlOverride w:ilvl='0'><w:startOverride w:val='3'/></w:lvlOverride></w:num><w:num w:numId='6'><w:abstractNumId w:val='2'/></w:num></w:numbering>
"@
    header = "<w:hdr $ns>$(Word-Paragraph 'Header text')</w:hdr>"
    footer = "<w:ftr $ns>$(Word-Paragraph 'Footer text')</w:ftr>"
    footnotes = "<w:footnotes $ns><w:footnote w:id='7'>$(Word-Paragraph 'Footnote text')</w:footnote></w:footnotes>"
    comments = "<w:comments $ns><w:comment w:id='12' w:author='Author'>$(Word-Paragraph 'Comment text')</w:comment></w:comments>"
}
foreach ($key in $mainParts.Keys) {
    $moreTypes += "<Override PartName='/content/$key.xml' ContentType='application/vnd.openxmlformats-officedocument.wordprocessingml.$key+xml'/>"
    $moreRelations += "<Relationship Id='$key' Type='$r/$key' Target='$key.xml'/>"
}
$moreTypes += "<Override PartName='/docProps/core.xml' ContentType='application/vnd.openxmlformats-package.core-properties+xml'/>"
$metaRelation = "<Relationship Id='core' Type='$pkg/metadata/core-properties' Target='docProps/core.xml'/>"
$complex = Docx-Entries (Word-Document $body) 'content/main.xml' $moreTypes $metaRelation
$complex['content/_rels/main.xml.rels'] = "<Relationships xmlns='$pkg'>$moreRelations<Relationship Id='img' Type='$r/image' Target='../media/image1.png'/><Relationship Id='web' Type='$r/hyperlink' Target='https://example.test/a?x=1&amp;y=2' TargetMode='External'/></Relationships>"
foreach ($key in $mainParts.Keys) { $complex["content/$key.xml"] = $mainParts[$key] }
$complex['docProps/core.xml'] = "<cp:coreProperties xmlns:cp='http://schemas.openxmlformats.org/package/2006/metadata/core-properties' xmlns:dc='http://purl.org/dc/elements/1.1/'><dc:title>Test metadata</dc:title></cp:coreProperties>"
$complex['media/image1.png'] = [Convert]::FromBase64String('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+jN1sAAAAASUVORK5CYII=')
Write-Zip 'structure.docx' $complex

$strictW = 'http://purl.oclc.org/ooxml/wordprocessingml/main'
$strictR = 'http://purl.oclc.org/ooxml/officeDocument/relationships'
$strict = Docx-Entries "<document xmlns='$strictW'><body><p><r><t>Strict namespace</t></r></p></body></document>"
$strict['_rels/.rels'] = "<Relationships xmlns='$pkg'><Relationship Id='root' Type='$strictR/officeDocument' Target='/word/document.xml'/></Relationships>"
Write-Zip 'strict.docx' $strict

[IO.File]::WriteAllBytes((Join-Path $Directory 'corrupt.docx'), [byte[]](80,75,3,4,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0))
Write-Zip 'bad-xml.docx' (Docx-Entries "<w:document $ns><w:body></w:document>")
Write-Zip 'dtd.docx' (Docx-Entries ('<!DOCTYPE w:document [<!ENTITY example "fixture">]>' + (Word-Document (Word-Paragraph '&example;'))))
Write-Zip 'external-entity.docx' (Docx-Entries ('<!DOCTYPE w:document SYSTEM "urn:docxreader:test">' + (Word-Document (Word-Paragraph 'DTD'))))
Write-Zip 'xml-depth.docx' (Docx-Entries (Word-Document (('<w:sdt>' * 68) + ('</w:sdt>' * 68))))
Write-Zip 'zip-limit.docx' (Docx-Entries (Word-Document (Word-Paragraph ('x' * (13 * 1024 * 1024)))))
$escape = Docx-Entries (Word-Document (Word-Paragraph 'Ignored'))
$escape['../escape.xml'] = '<invalid/>'
Write-Zip 'zip-traversal.docx' $escape
$escape = Docx-Entries (Word-Document (Word-Paragraph 'Ignored'))
$escape['_rels/.rels'] = "<Relationships xmlns='$pkg'><Relationship Id='main' Type='$r/officeDocument' Target='../../word/document.xml'/></Relationships>"
Write-Zip 'relationship-traversal.docx' $escape
$escape['_rels/.rels'] = "<Relationships xmlns='$pkg'><Relationship Id='main' Type='$r/officeDocument' Target='word/%2e%2e/document.xml'/></Relationships>"
Write-Zip 'encoded-traversal.docx' $escape
Write-Host "Generated DOCX fixtures in $Directory"
