# Dot-sourced by fixtures.ps1 with its OPC writer and namespaces in scope.
$body = "<w:p><w:pPr><w:pStyle w:val='Private'/></w:pPr><w:r><w:t>InheritedSecret</w:t></w:r><w:r><w:rPr><w:vanish w:val='0'/></w:rPr><w:t>Visible</w:t></w:r></w:p><w:p><w:r><w:rPr><w:rStyle w:val='HiddenChar'/></w:rPr><w:t>CharacterSecret</w:t></w:r><w:r><w:rPr><w:vanish/></w:rPr><w:t>DirectSecret</w:t></w:r></w:p>"
$parts = Docx-Entries (Word-Document $body)
$parts['word/_rels/document.xml.rels'] = "<Relationships xmlns='$pkg'><Relationship Id='style' Type='$r/styles' Target='styles.xml'/></Relationships>"
$parts['word/styles.xml'] = "<w:styles $ns><w:style w:type='paragraph' w:styleId='Base'><w:rPr><w:vanish/></w:rPr></w:style><w:style w:type='paragraph' w:styleId='Private'><w:basedOn w:val='Base'/></w:style><w:style w:type='character' w:styleId='HiddenChar'><w:rPr><w:vanish/></w:rPr></w:style></w:styles>"
Write-Zip 'visibility.docx' $parts

# A table's run properties are absolute in Word. Paragraph/character styles and
# direct run properties are applied afterwards, including inside wrappers.
$hiddenRun = '<w:r><w:rPr><w:vanish/></w:rPr><w:t>LabelSecret</w:t></w:r>'
$shownRun = '<w:r><w:rPr><w:vanish w:val="off"/></w:rPr><w:t>DirectVisible</w:t></w:r>'
$links = "<w:p><w:hyperlink w:anchor='LinkSecret'>$hiddenRun</w:hyperlink><w:hyperlink w:anchor='EmptyVisible'/><w:fldSimple w:instr='HYPERLINK FieldSecret'>$hiddenRun</w:fldSimple><w:hyperlink w:anchor='MixedVisible'>$hiddenRun<w:r><w:t>PublicLabel</w:t></w:r></w:hyperlink></w:p>"
$complexLink = "<w:p><w:r><w:fldChar w:fldCharType='begin'/><w:instrText>HYPERLINK ComplexSecret</w:instrText><w:fldChar w:fldCharType='separate'/></w:r>$hiddenRun<w:r><w:fldChar w:fldCharType='end'/></w:r></w:p>"
$nested = "<w:tbl><w:tblPr><w:tblStyle w:val='Public'/></w:tblPr><w:tr><w:tc>$(Word-Paragraph 'NestedVisible')</w:tc></w:tr></w:tbl>"
$table = "<w:tbl><w:tr><w:tc><w:sdt><w:sdtContent><w:p><w:r><w:t>DefaultSecret</w:t></w:r>$shownRun</w:p></w:sdtContent></w:sdt>$nested</w:tc></w:tr></w:tbl>"
$conditional = "<w:tbl><w:tblPr><w:tblStyle w:val='Regions'/><w:tblLook w:val='04A0'/></w:tblPr><w:tr><w:tc>$(Word-Paragraph 'CornerVisible')</w:tc><w:tc>$(Word-Paragraph 'HeaderSecret')</w:tc></w:tr><w:tr><w:tc>$(Word-Paragraph 'BandSecret')</w:tc><w:tc>$(Word-Paragraph 'OtherBandSecret')</w:tc></w:tr><w:tr><w:tc>$(Word-Paragraph 'SecondBandVisible')</w:tc></w:tr></w:tbl>"
$parts['word/document.xml'] = Word-Document ($links + $complexLink + $table + $conditional + (Word-Paragraph 'OutsideVisible'))
$tableStyles = @'
<w:style w:type="table" w:styleId="Base"><w:rPr><w:vanish/></w:rPr></w:style>
<w:style w:type="table" w:styleId="Derived" w:default="1"><w:basedOn w:val="Base"/></w:style>
<w:style w:type="table" w:styleId="Public"><w:basedOn w:val="Derived"/><w:rPr><w:vanish w:val="0"/></w:rPr></w:style>
<w:style w:type="table" w:styleId="Header"><w:tblStylePr w:type="firstRow"><w:rPr><w:vanish/></w:rPr></w:tblStylePr><w:tblStylePr w:type="band1Horz"><w:rPr><w:vanish/></w:rPr></w:tblStylePr></w:style>
<w:style w:type="table" w:styleId="Regions"><w:basedOn w:val="Header"/><w:tblStylePr w:type="nwCell"><w:rPr><w:vanish w:val="false"/></w:rPr></w:tblStylePr></w:style>
'@
$parts['word/styles.xml'] = "<w:styles $ns>$tableStyles</w:styles>"
Write-Zip 'table-visibility.docx' $parts
$parts['word/styles.xml'] = "<w:styles $ns><w:style w:type='table' w:default='1' w:styleId='Loop'><w:basedOn w:val='Loop'/></w:style></w:styles>"
Write-Zip 'table-cycle.docx' $parts

$parts['word/styles.xml'] = "<w:styles $ns><w:docDefaults><w:rPrDefault><w:rPr><w:vanish/></w:rPr></w:rPrDefault></w:docDefaults>$tableStyles<w:style w:type='paragraph' w:styleId='Flip'><w:rPr><w:vanish/></w:rPr></w:style><w:style w:type='character' w:styleId='FlipChar'><w:rPr><w:vanish/></w:rPr></w:style></w:styles>"
$flip = "<w:p><w:pPr><w:pStyle w:val='Flip'/></w:pPr><w:r><w:t>ParagraphSecret</w:t></w:r><w:r><w:rPr><w:rStyle w:val='FlipChar'/></w:rPr><w:t>CharacterVisible</w:t></w:r></w:p>"
$parts['word/document.xml'] = Word-Document ("<w:tbl><w:tblPr><w:tblStyle w:val='Public'/></w:tblPr><w:tr><w:tc>$(Word-Paragraph 'TableVisible')$flip</w:tc></w:tr></w:tbl>" + (Word-Paragraph 'DocumentSecret'))
Write-Zip 'style-precedence.docx' $parts

function Test-Field([string]$first, [string]$second, [string]$label) {
    "<w:p><w:r><w:fldChar w:fldCharType='begin'/><w:instrText>$first</w:instrText><w:instrText>$second</w:instrText><w:fldChar w:fldCharType='separate'/><w:t>$label</w:t><w:fldChar w:fldCharType='end'/></w:r></w:p>"
}
$command = 'HYPERLINK https://example.test/boundary'
$padding = ' ' * (8192 - $command.Length)
$fields = (Test-Field $command $padding 'Exact') + (Test-Field $command ($padding + ' ') 'Over') +
          (Test-Field (' ' * 8193) $command 'FirstOver')
Write-Zip 'field-length.docx' (Docx-Entries (Word-Document $fields))

$firstSection = "<w:p><w:pPr><w:sectPr><w:headerReference w:type='default' r:id='h'/></w:sectPr></w:pPr></w:p>"
$parts = Docx-Entries (Word-Document ($firstSection + (Word-Paragraph 'SectionTwo') + '<w:sectPr/>'))
$parts['word/_rels/document.xml.rels'] = "<Relationships xmlns='$pkg'><Relationship Id='h' Type='$r/header' Target='header.xml'/></Relationships>"
$parts['word/header.xml'] = "<w:hdr $ns>$(Word-Paragraph 'RepeatedHeader')</w:hdr>"
Write-Zip 'headers.docx' $parts

# The final implicit section is subject to the same cap as explicit sections.
$sectionBreak = '<w:p><w:pPr><w:sectPr/></w:pPr></w:p>'
Write-Zip 'sections-limit.docx' (Docx-Entries (Word-Document (($sectionBreak * 2048) + (Word-Paragraph 'Tail'))))
$wideRow = '<w:tc><w:p/></w:tc>' * 129
Write-Zip 'columns-limit.docx' (Docx-Entries (Word-Document "<w:tbl><w:tr>$wideRow</w:tr></w:tbl>"))

$lists = Docx-Entries (Word-Document "<w:p><w:pPr><w:numPr><w:numId w:val='32'/></w:numPr></w:pPr><w:r><w:t>Shared</w:t></w:r></w:p>")
$lists['word/_rels/document.xml.rels'] = "<Relationships xmlns='$pkg'><Relationship Id='n' Type='$r/numbering' Target='numbering.xml'/></Relationships>"
$instances = (1..32 | ForEach-Object { "<w:num w:numId='$_'><w:abstractNumId w:val='1'/></w:num>" }) -join ''
$lists['word/numbering.xml'] = "<w:numbering $ns><w:abstractNum w:abstractNumId='1'><w:lvl w:ilvl='0'><w:start w:val='4'/></w:lvl></w:abstractNum>$instances</w:numbering>"
Write-Zip 'shared.docx' $lists

# Valid ZIP comments are opaque. The compressed XML and directory remain unchanged.
$comment = $utf8.GetBytes('ordinary archive comment')
$base = [IO.File]::ReadAllBytes((Join-Path $Directory 'shared.docx'))
$base[$base.Length - 2] = $comment.Length
[IO.File]::WriteAllBytes((Join-Path $Directory 'comment.docx'), [byte[]]($base + $comment))

# Bounded structure-aware input generation with an independent plain-text oracle.
$random = [Random]::new(101)
for ($i = 0; $i -lt 128; $i++) {
    $paragraphs = for ($j = 0; $j -lt (2 + $i % 11); $j++) {
        $value = "Word-$($random.Next(1000000))"
        $run = "<w:r><w:t>$value</w:t></w:r>"
        if ($random.Next(2)) { $run = "<w:ins>$run</w:ins>" }
        [pscustomobject]@{ Xml = "<w:p>$run</w:p>"; Text = $value }
    }
    $stem = 'generated-{0:D3}' -f $i
    Write-Zip "$stem.docx" (Docx-Entries (Word-Document ($paragraphs.Xml -join '')))
    [IO.File]::WriteAllText((Join-Path $Directory "$stem.txt"), ($paragraphs.Text -join "`n`n") + "`n", $utf8)
}
