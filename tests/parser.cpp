#include "package.h"
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>

namespace {

void check(bool condition, const char* what) {
    if (!condition) throw std::runtime_error(what);
}

void contains(const std::string& text, std::string_view token) {
    if (text.find(token) == std::string::npos) throw std::runtime_error("Missing: " + std::string(token));
}

void missing(const std::string& text, std::string_view token) {
    if (text.find(token) != std::string::npos) throw std::runtime_error("Unexpected: " + std::string(token));
}

void reject(const std::filesystem::path& path, std::string_view reason) {
    try {
        docx::read(path);
    } catch (const std::runtime_error& error) {
        contains(error.what(), reason);
        return;
    }
    throw std::runtime_error("Invalid DOCX accepted: " + docx::narrow(path.filename().native()));
}

std::string fileBytes(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    check(input.is_open(), "Could not read a test file.");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

}

int wmain(int argc, wchar_t** argv) {
    try {
        check(argc == 3 || argc == 4, "Expected the fixtures directory and a new export path.");
        const std::filesystem::path dir(argv[1]), exported(argv[2]);
        const auto simple = dir / L"simple.docx";
        const auto unicode = dir / L"Český dokument.docx";
        const auto structure = dir / L"structure.docx";
        const auto original = fileBytes(structure);
        const auto first = docx::read(simple);
        check(first.preview == "Hello from DocxReader.\n", "Incorrect simple preview.");
        check(first.text == first.preview, "Incorrect simple text export.");
        check(docx::read(dir / L"empty.docx").preview.empty(), "Empty document produced text.");
        contains(docx::read(dir / L"strict.docx").preview, "Strict namespace");
        check(docx::read(unicode).preview == "Příliš žluťoučký kůň 🐎\n", "Unicode changed.");
        const auto large = docx::read(dir / L"large.docx");
        check(large.preview.size() > 1024 * 1024, "Large fixture rendered too little text.");
        contains(large.preview, "Line 0000");
        contains(large.preview, "Line 5999");
        std::cout << "PASS simple, empty, strict, Unicode and large documents\n";

        auto doc = docx::read(structure);
        for (const auto fragment : {"## A heading", "3. Outer one", "    3.a) Inner one", "4. Outer two",
                                    "    4.a) Inner two", "- Bullet", "| Column A | Column B |",
                                    "Example (https://example.test/a?x=1&y=2)\nNext line", "\n---\n\nNext page[1]",
                                    "Header text", "Footer text", "[1] Footnote text",
                                    "Left [OBRÁZEK: original.png] right"}) contains(doc.preview, fragment);
        check(doc.preview.find("Header text") < doc.preview.find("A heading") &&
              doc.preview.find("Before image") < doc.preview.find("[OBRÁZEK:") &&
              doc.preview.find("[OBRÁZEK:") < doc.preview.find("Column A") &&
              doc.preview.find("Column A") < doc.preview.find("After table") &&
              doc.preview.find("After table") < doc.preview.find("Footer text") &&
              doc.preview.find("Footer text") < doc.preview.find("Footnote text"),
              "Order of document blocks changed.");
        missing(doc.preview, "Alternative text");
        missing(doc.preview, "Comment text");
        missing(doc.preview, "Test metadata");
        missing(doc.text, "## A heading");
        contains(doc.markdown, "## A heading");
        contains(doc.markdown, "[Example](<https://example.test/a?x=1&y=2>)");
        contains(doc.markdown, "[Bookmark](<#bookmark>) then [Field link](<https://example.test/field>)");
        contains(doc.markdown, "| --- | --- |");
        contains(doc.markdown, "one\\|two");
        contains(doc.markdown, "three<br>four");
        contains(doc.markdown, "[^1]: Footnote text");
        contains(doc.markdown, "&lt;img");
        missing(doc.markdown, "<img");
        std::cout << "PASS headings, numbering, structured order, images, tables, links, and notes\n";

        docx::Options options;
        options.imageAlt = true;
        options.metadata = true;
        options.comments = true;
        options.headers = false;
        options.footnotes = false;
        options.tables = false;
        options.markdownHeadings = false;
        const auto custom = docx::read(structure, options);
        contains(custom.preview, "[OBRÁZEK: original.png — Alternative text]");
        contains(custom.preview, "Column A\tColumn B");
        contains(custom.preview, "[Comment 1] Author: Comment text");
        contains(custom.preview, "title: Test metadata");
        for (const auto fragment : {"## A heading", "Header text", "Footer text", "Footnote text"})
            missing(custom.preview, fragment);
        options.images = false;
        const auto hidden = docx::read(structure, options);
        missing(hidden.preview, "OBRÁZEK");
        contains(hidden.preview, "Left  right");
        std::cout << "PASS options and TXT/Markdown output\n";

        reject(dir / L"corrupt.docx", "central directory");
        reject(dir / L"bad-xml.docx", "Invalid or unsupported XML");
        reject(dir / L"dtd.docx", "DTDs");
        reject(dir / L"external-entity.docx", "DTDs");
        reject(dir / L"xml-depth.docx", "Invalid or unsupported XML");
        reject(dir / L"zip-traversal.docx", "unsafe or duplicate");
        reject(dir / L"zip-limit.docx", "expansion limit");
        reject(dir / L"relationship-traversal.docx", "escapes the archive");
        reject(dir / L"encoded-traversal.docx", "Unsafe OOXML part path");
        std::cout << "PASS corrupt ZIP/XML, DTD/XXE, depth, traversal and expansion rejection\n";

        auto readOther = std::async(std::launch::async, [=] { return docx::read(unicode); });
        check(docx::read(structure).preview == doc.preview, "Reload changed document rendering.");
        contains(readOther.get().preview, "Příliš");
        check(fileBytes(structure) == original, "Reading or reloading modified the original.");
        docx::exportNew(exported, doc.text, false);
        check(fileBytes(exported) == doc.text, "TXT export did not contain UTF-8 output.");
        bool refusedExisting = false;
        bool refusedDocx = false;
        try { docx::exportNew(exported, "different", false); } catch (const std::runtime_error&) { refusedExisting = true; }
        try { docx::exportNew(structure, "different", false); } catch (const std::runtime_error&) { refusedDocx = true; }
        check(refusedExisting && refusedDocx && fileBytes(exported) == doc.text && fileBytes(structure) == original,
              "Export permitted an overwrite.");
        std::stop_source cancellation;
        cancellation.request_stop();
        bool cancelled = false;
        try { docx::read(simple, {}, cancellation.get_token()); }
        catch (const std::runtime_error& error) { contains(error.what(), "cancelled"); cancelled = true; }
        check(cancelled, "Cancellation did not stop the read.");
        if (argc == 4) {
            const std::filesystem::path corpus(argv[3]);
            auto raw = fileBytes(corpus / "comment.docx");
            std::vector<unsigned char> canonical(raw.begin(), raw.end());
            const auto directory = docx::canonicalDirectory(canonical);
            check(directory.offset + directory.size + 22 == canonical.size() &&
                  canonical.size() < raw.size() && canonical.back() == 0 && directory.count > 0,
                  "miniz input still contains the unvalidated ZIP comment.");
            docx::Package budget(simple, {});
            budget.spend();
            try { budget.spend(8 * docx::MiB); check(false, "Work limit missing."); }
            catch (const std::runtime_error& error) { contains(error.what(), "work limit"); }
            const auto visible = docx::read(corpus / "visibility.docx");
            for (const auto* output : {&visible.preview, &visible.text, &visible.markdown}) {
                contains(*output, "Visible");
                missing(*output, "Secret");
            }
            docx::Options reveal;
            reveal.hiddenText = true;
            const auto all = docx::read(corpus / "visibility.docx", reveal);
            for (auto label : {"InheritedSecret", "CharacterSecret", "DirectSecret"}) contains(all.text, label);
            for (bool tables : {true, false}) {
                docx::Options mode;
                mode.tables = tables;
                const auto filtered = docx::read(corpus / "table-visibility.docx", mode);
                for (const auto* output : {&filtered.preview, &filtered.text, &filtered.markdown}) {
                    missing(*output, "Secret");
                    for (auto token : {"DirectVisible", "CornerVisible", "NestedVisible", "OutsideVisible",
                                       "SecondBandVisible", "MixedVisible", "PublicLabel", "EmptyVisible"})
                        contains(*output, token);
                }
                mode.hiddenText = true;
                const auto shown = docx::read(corpus / "table-visibility.docx", mode);
                for (const auto* output : {&shown.preview, &shown.text, &shown.markdown})
                    for (auto token : {"DefaultSecret", "LabelSecret", "HeaderSecret", "OtherBandSecret",
                                       "ComplexSecret", "FieldSecret", "LinkSecret"})
                        contains(*output, token);
            }
            reject(corpus / "table-cycle.docx", "inheritance");
            const auto cascade = docx::read(corpus / "style-precedence.docx");
            for (const auto* output : {&cascade.preview, &cascade.text, &cascade.markdown}) {
                contains(*output, "TableVisible");
                contains(*output, "CharacterVisible");
                missing(*output, "Secret");
            }
            reject(corpus / "sections-limit.docx", "too many sections");
            reject(corpus / "columns-limit.docx", "column limit");
            docx::Package nearLimit(dir / L"large.docx", {});
            nearLimit.spend(8 * docx::MiB - 1024);
            try { nearLimit.xml("word/document.xml"); check(false, "XML extraction ignored its work budget."); }
            catch (const std::runtime_error& error) { contains(error.what(), "work limit"); }
            const auto fields = docx::read(corpus / "field-length.docx");
            check(fields.text == "Exact (https://example.test/boundary)\n\nOver\n\nFirstOver\n",
                  "Split field instructions did not respect the exact byte limit.");
            contains(fields.markdown, "[Exact](<https://example.test/boundary>)");
            missing(fields.markdown, "[Over]");
            const auto sections = docx::read(corpus / "headers.docx");
            for (const auto* output : {&sections.preview, &sections.text, &sections.markdown}) {
                const auto firstHeader = output->find("RepeatedHeader");
                check(firstHeader != std::string::npos && output->find("RepeatedHeader", firstHeader + 1) <
                      output->find("SectionTwo"), "Inherited header was omitted or out of order.");
            }
            std::cout << "PASS table style inheritance, regions, hidden links, field boundaries and repeated headers\n";
            const auto shared = docx::read(corpus / "shared.docx");
            contains(shared.preview, "4. Shared");
            check(docx::read(corpus / "comment.docx").markdown == shared.markdown, "ZIP comment changed the document.");
            try {
                docx::read(corpus / "absent.docx", {}, cancellation.get_token());
                check(false, "Cancelled read accessed disk.");
            } catch (const std::runtime_error& error) { contains(error.what(), "cancelled"); }
            reject(corpus / "linked" / "simple.docx", "local");
            const auto junctionExport = corpus / "linked" / "unexpected.txt";
            bool redirected = false;
            try { docx::exportNew(junctionExport, "test", false); redirected = true; }
            catch (const std::runtime_error&) {}
            check(!redirected && !std::filesystem::exists(corpus / "local-parent" / "unexpected.txt"),
                  "Export followed a reparse point.");
            const auto concurrent = corpus / "concurrent.txt";
            auto publish = [&](std::string text) {
                try { docx::exportNew(concurrent, text, false); return true; }
                catch (const std::runtime_error&) { return false; }
            };
            auto pending = std::async(std::launch::async, publish, "first");
            const bool second = publish("second");
            const bool first = pending.get();
            check(first != second && fileBytes(concurrent) == (first ? "first" : "second"),
                  "Concurrent publication replaced an existing export.");
            size_t generated = 0;
            for (const auto& entry : std::filesystem::directory_iterator(corpus)) {
                auto path = entry.path();
                if (path.extension() != ".docx" || !path.stem().wstring().starts_with(L"generated-")) continue;
                const auto rendered = docx::read(path);
                check(rendered.text == fileBytes(path.replace_extension(".txt")), "Generated text differs from oracle.");
                ++generated;
            }
            check(generated == 128, "Incomplete generated corpus.");
            for (const auto& parent : {corpus, exported.parent_path()})
                for (const auto& entry : std::filesystem::directory_iterator(parent))
                    check(!entry.path().filename().wstring().starts_with(L".DocxReader-"), "Residual export staging file.");
            std::cout << "PASS hidden styles, shared lists, ZIP comment, local handles, cancellation, atomic export and 128 generated documents\n";
        }
        std::cout << "PASS independent reads, reload, cancellation, and source integrity\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
