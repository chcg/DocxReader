#include "document.h"
#include "rich_text.h"

#include <algorithm>
#include <map>
#include <utility>
#include <unordered_set>

namespace docx {
namespace {

enum class Format { Preview, Text, Markdown };

void add(std::string& out, std::string_view value) {
    if (value.size() > maxOutput - out.size()) invalid("The extracted text exceeds the 8 MiB output limit.");
    out += value;
}

std::string escape(std::string_view text, Package& package) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if ((i & 4095) == 0) package.spend(1 + std::min<size_t>(4096, text.size() - i) / 32);
        const char c = text[i];
        switch (c) {
            case '<': add(out, "&lt;"); break;
            case '>': add(out, "&gt;"); break;
            case '&': add(out, "&amp;"); break;
            case '\\': case '`': case '*': case '_': case '[': case ']': case '#':
            case '!': case '|': case '+': case '-': case '~': case '.': case '=': case ')':
                add(out, "\\");
                [[fallthrough]];
            default: add(out, std::string_view(&c, 1));
        }
    }
    return out;
}

std::string urlDestination(std::string_view target) {
    if (target.empty() || target.size() > 8192) return {};
    std::string scheme(target.substr(0, std::min(target.size(), size_t{8})));
    for (char& c : scheme) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (!target.starts_with('#') && !scheme.starts_with("https://") &&
        !scheme.starts_with("http://") && !scheme.starts_with("mailto:")) return {};
    constexpr std::string_view hex = "0123456789ABCDEF";
    std::string uri;
    for (const unsigned char c : target) {
        if (c <= 32 || c >= 127 || c == '<' || c == '>' || c == '\\' || c == '(' || c == ')') {
            uri += '%';
            uri += hex[c >> 4];
            uri += hex[c & 15];
        } else {
            uri += c;
        }
    }
    return uri;
}

const Node* alternate(const Node& node, Package& package) {
    for (const auto& child : node.children) {
        package.spend();
        if (child.is(Ns::Markup, "Choice") && child.supportedChoice) return &child;
    }
    return node.child(Ns::Markup, "Fallback");
}

const Node* descendant(const Node& node, Ns ns, std::string_view name, Package& package) {
    package.spend();
    if (node.is(ns, name)) return &node;
    for (const auto& child : node.children) {
        if (const auto* found = descendant(child, ns, name, package)) return found;
    }
    return nullptr;
}

bool wrapper(const Node& node) {
    return node.word("sdt") || node.word("sdtContent") || node.word("smartTag") || node.word("customXml") ||
           node.word("ins") || node.word("moveTo") || node.word("fldSimple") || node.word("dir") ||
           node.word("bdo") || node.word("txbxContent") || node.is(Ns::Markup, "Choice") ||
           node.is(Ns::Markup, "Fallback");
}

void collectTableItems(const Node& parent, std::string_view tag, std::vector<const Node*>& result, Package& package) {
    for (const auto& node : parent.children) {
        package.spend();
        if (node.word(tag)) {
            const auto* props = node.child(tag == "tr" ? "trPr" : "tcPr");
            if (props && props->child(tag == "tr" ? "del" : "cellDel")) continue;
            if (result.size() >= (tag == "tr" ? 20000u : 128u)) invalid("A table exceeds its row or column limit.");
            result.push_back(&node);
        }
        else if (node.is(Ns::Markup, "AlternateContent")) {
            if (const auto* selected = alternate(node, package)) collectTableItems(*selected, tag, result, package);
            else invalid("A table contains an unsupported alternate row or cell without a fallback.");
        } else if (wrapper(node)) {
            collectTableItems(node, tag, result, package);
        }
    }
}

std::string oneLine(std::string_view text) {
    std::string result(text);
    for (auto& c : result) if (static_cast<unsigned char>(c) < 32 || c == 127) c = ' ';
    return result;
}

std::string fieldTarget(std::string_view instruction) {
    if (instruction.size() > 8192) return {};
    auto token = [&]() {
        const auto first = instruction.find_first_not_of(" \t\r\n");
        if (first == std::string_view::npos) { instruction = {}; return std::string{}; }
        instruction.remove_prefix(first);
        if (instruction.front() != '"') {
            const auto end = instruction.find_first_of(" \t\r\n");
            std::string result(instruction.substr(0, end));
            instruction.remove_prefix(result.size());
            return result;
        }
        instruction.remove_prefix(1);
        std::string result;
        while (!instruction.empty()) {
            char c = instruction.front();
            instruction.remove_prefix(1);
            if (c == '"') return result;
            if (c == '\\' && !instruction.empty() && (instruction.front() == '"' || instruction.front() == '\\')) {
                c = instruction.front();
                instruction.remove_prefix(1);
            }
            result += c;
        }
        return std::string{};
    };
    auto command = token();
    for (auto& c : command) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    if (command != "HYPERLINK") return {};
    std::string target, anchor;
    while (!instruction.empty()) {
        const auto argument = token();
        if (argument == "\\l" || argument == "\\L") anchor = token();
        else if (argument == "\\o" || argument == "\\t" || argument == "\\O" || argument == "\\T") token();
        else if (target.empty() && !argument.empty() && argument.front() != '\\') target = argument;
    }
    if (!anchor.empty() && target.find('#') == std::string::npos) target += "#" + anchor;
    return target;
}

struct Part {
    std::string path;
    Node root;
    Relations relations;
};

class Parts {
public:
    Parts(const std::filesystem::path& path, std::stop_token stop) : package(path, stop) {
        main = &load(package.mainPart(), "document", true);
    }

    const Part& load(const std::string& path, std::string_view tag, bool links, Ns space = Ns::Word) {
        auto found = parts.find(path);
        if (found == parts.end()) {
            if (parts.size() + chunks_.size() >= 96) invalid("The document refers to too many OOXML parts.");
            auto root = package.xml(path);
            auto rels = links ? package.relations(path) : Relations{};
            found = parts.emplace(path, Part{path, std::move(root), std::move(rels)}).first;
        }
        if (!found->second.root.is(space, tag))
            invalid("An OOXML part has an unexpected root element.");
        return found->second;
    }

    const Part* related(std::string_view type, std::string_view tag, bool links = false) {
        const auto name = relatedPart(package, main->path, main->relations, type);
        return name.empty() ? nullptr : &load(name, tag, links);
    }

    const Part* metadata() {
        const auto name = relatedPart(package, "", package.relations(""), "core-properties");
        return name.empty() ? nullptr : &load(name, "coreProperties", false, Ns::Core);
    }

    const std::string& chunk(const std::string& path) {
        auto found = chunks_.find(path);
        if (found != chunks_.end()) return found->second;
        if (chunks_.size() + parts.size() >= 96) invalid("Too many embedded parts.");
        const auto mime = package.contentType(path);
        std::optional<std::string> text;
        if (mime == "text/html" || mime == "application/xhtml+xml") text = package.htmlText(path);
        if (!text) text = "[Embedded content: " + oneLine(path) + " (" + oneLine(mime) + ")]";
        return chunks_.emplace(path, std::move(*text)).first->second;
    }

    Package package;
    const Part* main = nullptr;

private:
    std::map<std::string, Part> parts;
    std::map<std::string, std::string> chunks_;
};

struct Sections {
    std::array<const Part*, 3> headers{};
    std::array<const Part*, 3> footers{};
};

struct Section {
    size_t begin;
    size_t end;
    Sections parts;
    bool firstPage = false;
};

Sections sectionParts(Parts& parts, const Node* properties, Sections current) {
    if (!properties) return current;
    for (const auto& node : properties->children) {
        const bool header = node.word("headerReference");
        if (!header && !node.word("footerReference")) continue;
        const auto type = node.attr("type");
        const size_t index = type == "first" ? 1 : type == "even" ? 2 : 0;
        const auto* rel = relation(parts.main->relations, node.attr("id", Ns::Rel), header ? "header" : "footer");
        if (!rel || rel->external) continue;
        const auto path = parts.package.internal(parts.main->path, *rel);
        (header ? current.headers : current.footers)[index] = &parts.load(path, header ? "hdr" : "ftr", true);
    }
    return current;
}

bool enabled(const Node* node) {
    if (!node) return false;
    const auto value = val(node);
    return value != "0" && value != "false" && value != "off";
}

std::vector<Section> split(Parts& parts, const Node& body, bool includeHeaders) {
    size_t first = 0;
    Sections previous;
    std::vector<Section> sections;
    for (size_t i = 0; i < body.children.size(); ++i) {
        const auto& node = body.children[i];
        const auto* props = node.child("pPr");
        const Node* end = node.word("p") && props ? props->child("sectPr") : nullptr;
        const bool final = node.word("sectPr");
        if (final) end = &node;
        if (!end) continue;
        if (sections.size() >= 2048) invalid("The DOCX has too many sections.");
        if (includeHeaders) previous = sectionParts(parts, end, previous);
        sections.push_back({first, final ? i : i + 1, previous, enabled(end->child("titlePg"))});
        first = i + 1;
    }
    if (first < body.children.size() || sections.empty()) {
        if (sections.size() >= 2048) invalid("The DOCX has too many sections.");
        sections.push_back({first, body.children.size(), previous, false});
    }
    return sections;
}

using Notes = std::unordered_map<int, const Node*>;

Notes noteDefinitions(const Part* part, std::string_view tag) {
    Notes notes;
    if (!part) return notes;
    for (const auto& node : part->root.children) {
        const auto id = number(node.attr("id"));
        const auto type = node.attr("type");
        if (node.word(tag) && id >= 0 && (type.empty() || type == "normal")) notes.emplace(id, &node);
    }
    return notes;
}

struct References {
    std::vector<int> order;
    std::unordered_map<int, int> ids;

    int label(int id) {
        auto [it, inserted] = ids.emplace(id, static_cast<int>(order.size() + 1));
        if (inserted) order.push_back(id);
        return it->second;
    }
};

class Renderer {
public:
    Renderer(Parts& parts, const Options& options, Format format, const Styles& styles, const Numbering& definitions)
        : parts_(parts), options_(options), format_(format), styles_(styles), numbering_(definitions.independent()) {}

    std::string document(const Node& body, const std::vector<Section>& sections,
                         const Part* meta, const Part* footnotes, const Part* endnotes, const Part* comments, bool evenPages) {
        std::string out;
        if (meta) metadata(out, *meta);
        const auto foot = noteDefinitions(footnotes, "footnote");
        const auto end = noteDefinitions(endnotes, "endnote");
        end_ = &end;
        const auto comment = noteDefinitions(comments, "comment");
        foot_ = &foot;
        comments_ = &comment;
        for (const auto& section : sections) {
            sectionParts(out, section.parts.headers, true, section.firstPage, evenPages);
            for (auto i = section.begin; i < section.end; ++i)
                block(out, body.children[i], *parts_.main, numbering_);
            finishParagraph(out);
            sectionParts(out, section.parts.footers, false, section.firstPage, evenPages);
        }
        if (!fields_.empty()) { add(out, "[Unterminated field]\n\n"); fields_.clear(); }
        if (footnotes) appendNotes(out, *footnotes, foot, footRefs_, "Footnotes");
        if (endnotes) appendNotes(out, *endnotes, end, endRefs_, "Endnotes");
        if (comments) appendNotes(out, *comments, comment, commentRefs_, "Comments");
        if (out == "\n\n") out.clear(); // canonical empty Word document
        else if (out.ends_with("\n\n")) out.pop_back();
        else if (!out.empty() && out.back() != '\n') add(out, "\n");
        return out;
    }

private:
    void add(std::string& out, std::string_view value) const {
        parts_.package.spend(1 + value.size() / 32);
        docx::add(out, value);
    }

    std::string outputText(std::string_view text, Format format) const {
        if (format == Format::Markdown) return escape(text, parts_.package);
        parts_.package.spend(1 + text.size() / 32);
        return std::string(text);
    }

    void metadata(std::string& out, const Part& meta) const {
        const std::pair<Ns, std::string_view> keys[] = {
            {Ns::Dublin, "title"}, {Ns::Dublin, "subject"}, {Ns::Dublin, "creator"},
            {Ns::Dublin, "description"}, {Ns::Dublin, "language"}, {Ns::Core, "keywords"},
            {Ns::Core, "category"}, {Ns::Core, "lastModifiedBy"}, {Ns::DublinTerms, "created"},
            {Ns::DublinTerms, "modified"}
        };
        std::string fields;
        for (const auto& [ns, key] : keys) {
            const auto* value = meta.root.child(ns, key);
            if (!value || value->text.empty()) continue;
            add(fields, "- ");
            add(fields, key);
            add(fields, ": ");
            add(fields, outputText(oneLine(value->text), format_));
            add(fields, "\n");
        }
        if (!fields.empty()) {
            heading(out, "Metadata");
            add(out, fields);
            add(out, "\n");
        }
    }

    void heading(std::string& out, std::string_view name) const {
        if (format_ == Format::Markdown) add(out, "## ");
        add(out, "[");
        add(out, name);
        add(out, "]\n\n");
    }

    void sectionParts(std::string& out, const std::array<const Part*, 3>& list,
                      bool header, bool firstPage, bool evenPages) {
        const auto names = header ? std::array{"Header", "First-page header", "Even-page header"} :
                                    std::array{"Footer", "First-page footer", "Even-page footer"};
        std::unordered_set<const Part*> written;
        for (const auto i : {1, 0, 2}) {
            if ((i == 1 && !firstPage) || (i == 2 && !evenPages) || !list[i] ||
                !written.insert(list[i]).second) continue;
            auto cached = headers_.find(list[i]);
            std::string rendered;
            if (cached == headers_.end()) {
                auto local = numbering_.independent();
                const auto commentsBefore = commentRefs_.order.size();
                story(rendered, list[i]->root, *list[i], local);
                if (rendered.find_first_not_of(" \t\r\n") == std::string::npos) std::string().swap(rendered);
                // A comment marker is emitted on first reference only.
                if (commentRefs_.order.size() == commentsBefore)
                    cached = headers_.emplace(list[i], std::move(rendered)).first;
            }
            const auto& section = cached == headers_.end() ? rendered : cached->second;
            if (section.empty()) continue;
            heading(out, names[i]);
            add(out, section);
        }
    }

    void appendNotes(std::string& out, const Part& part, const Notes& definitions,
                     const References& refs, std::string_view title) {
        if (refs.order.empty()) return;
        heading(out, title);
        const bool numbered = title != "Comments";
        const auto& order = refs.order;
        collecting_ = false;
        for (size_t i = 0; i < order.size(); ++i) {
            const auto found = definitions.find(order[i]);
            if (found == definitions.end()) continue;
            const auto& node = *found->second;
            const auto label = (title == "Endnotes" && !foot_->empty() ? "E" : "") + std::to_string(i + 1);
            if (numbered && format_ == Format::Markdown) add(out, "[^" + label + "]: ");
            else add(out, numbered ? "[" + label + "] " : "[Comment " + label + "] ");
            if (!numbered && !node.attr("author").empty()) {
                add(out, outputText(oneLine(node.attr("author")), format_));
                add(out, ": ");
            }
            auto local = numbering_.independent();
            std::string body;
            story(body, node, part, local);
            if (body.ends_with("\n\n")) body.resize(body.size() - 2);
            if (numbered && format_ == Format::Markdown) {
                std::string_view lines(body);
                while (!lines.empty()) {
                    const auto end = lines.find('\n');
                    add(out, lines.substr(0, end));
                    if (end == std::string_view::npos) break;
                    add(out, "\n    ");
                    lines.remove_prefix(end + 1);
                }
            } else {
                add(out, body);
            }
            add(out, "\n\n");
        }
        collecting_ = true;
    }

    static bool ignorable(const Node& n) {
        if (n.ns != Ns::Word) return false;
        return n.name.ends_with("Pr") || n.name.ends_with("RangeStart") || n.name.ends_with("RangeEnd") ||
               n.word("del") || n.word("moveFrom") || n.word("bookmarkStart") || n.word("bookmarkEnd") ||
               n.word("proofErr") || n.word("lastRenderedPageBreak") || n.word("commentReference") ||
               n.word("footnoteReference") || n.word("endnoteReference") || n.word("footnoteRef") ||
               n.word("endnoteRef") || n.word("annotationRef") || n.word("instrText") ||
               n.word("delInstrText") || n.word("delText") || n.word("permStart") || n.word("permEnd");
    }

    void block(std::string& out, const Node& node, const Part& part, Numbering& lists) {
        parts_.package.spend();
        if (node.word("p")) {
            const auto style = styles_.paragraph(node, tableHidden_);
            const auto* props = node.child("pPr");
            std::string content;
            const auto hiddenBefore = hiddenRuns_;
            paragraphInline(content, node, part, lists, style.hidden);
            if (content.empty() && !fields_.empty() && !fields_.back().separated) return;
            const auto* mark = props ? props->child("rPr") : nullptr;
            if (mark && (mark->child("del") || mark->child("moveFrom"))) {
                // The surviving paragraph mark supplies paragraph-level formatting.
                add(joined_, content);
                return;
            }
            if (!joined_.empty()) {
                add(joined_, content);
                content.swap(joined_);
                joined_.clear();
            }
            if (props && enabled(props->child("pageBreakBefore"))) add(out, "\n---\n\n");
            const auto label = lists.label(style.num, style.level, style.styleId);
            if (!label.empty() && !(content.empty() && hiddenBefore != hiddenRuns_)) {
                const auto first = label.find_first_not_of(' ');
                const auto last = label.find_last_not_of(' ');
                const bool ordered = first != std::string::npos && last > first &&
                    (label[last] == '.' || label[last] == ')') && last - first <= 9 &&
                    label.find_first_not_of("0123456789", first) == last;
                add(out, format_ != Format::Markdown || ordered || label.substr(first == std::string::npos ? 0 : first) == "- "
                             ? label : escape(oneLine(label), parts_.package));
            }
            if (style.heading >= 0 && style.heading <= 8 && !content.empty() && options_.markdownHeadings &&
                format_ != Format::Text && label.empty()) {
                if (style.heading < 6) add(out, std::string(style.heading + 1, '#'));
                else add(out, "[H" + std::to_string(style.heading + 1) + "]");
                add(out, " ");
            }
            add(out, content);
            add(out, "\n\n");
        } else if (node.ns == Ns::Math) {
            finishParagraph(out);
            add(out, outputText(equationText(node, parts_.package, styles_, false, options_.hiddenText), format_));
            add(out, "\n\n");
        } else if (node.word("altChunk")) {
            finishParagraph(out);
            const auto* rel = relation(part.relations, node.attr("id", Ns::Rel), "aFChunk");
            if (rel && !rel->external) add(out, outputText(parts_.chunk(parts_.package.internal(part.path, *rel)), format_));
            else add(out, "[Embedded content unavailable]");
            add(out, "\n\n");
        } else if (node.word("tbl")) {
            finishParagraph(out);
            table(out, node, part, lists);
        } else if (node.is(Ns::Markup, "AlternateContent")) {
            if (const auto* selected = alternate(node, parts_.package)) block(out, *selected, part, lists);
            else add(out, "[Unsupported alternate content]\n\n");
        } else if (wrapper(node)) {
            for (const auto& child : node.children) block(out, child, part, lists);
        } else if (!ignorable(node)) {
            finishParagraph(out);
            add(out, outputText("[Unsupported block: " + node.name + "]", format_));
            add(out, "\n\n");
        }
    }

    struct Field {
        size_t start;
        std::string instruction;
        size_t hiddenAtStart;
        bool separated = false, oversized = false, suppressed = false, previousResult = false, dynamic = false;
    };
    std::vector<Field> fields_;
    std::string joined_;

    void finishParagraph(std::string& out) {
        if (joined_.empty()) return;
        add(out, joined_);
        add(out, "\n\n");
        joined_.clear();
    }

    // A header, cell, note or text box is a separate text flow. A field may
    // span paragraphs inside that flow, but cannot consume another story.
    void story(std::string& out, const Node& root, const Part& part, Numbering& lists) {
        auto outer = std::exchange(fields_, {});
        auto outerJoined = std::exchange(joined_, {});
        for (const auto& child : root.children) block(out, child, part, lists);
        finishParagraph(out);
        joined_ = std::move(outerJoined);
        if (!fields_.empty()) add(out, "[Unterminated field]\n\n");
        fields_ = std::move(outer);
    }

    void missingField(std::string& out, std::string_view instruction) {
        const auto first = instruction.find_first_not_of(" \t\r\n");
        if (first == instruction.npos) { add(out, "[Field]"); return; }
        instruction.remove_prefix(first);
        const auto command = instruction.substr(0, instruction.find_first_of(" \t\r\n"));
        add(out, "[");
        add(out, outputText(command.substr(0, 64), format_));
        add(out, "]");
    }

    void fieldDelimiter(std::string& out, std::string_view kind) {
        if (kind == "begin") {
            if (fields_.size() >= 32) invalid("The DOCX has too many nested Word fields.");
            const bool suppressed = !fields_.empty() && (!fields_.back().separated || fields_.back().suppressed);
            if (suppressed && !fields_.back().separated) fields_.back().dynamic = true;
            fields_.push_back({out.size(), {}, hiddenRuns_, false, false, suppressed});
        } else if (!fields_.empty() && kind == "separate") {
            fields_.back().separated = true;
            fields_.back().start = out.size();
        } else if (!fields_.empty() && kind == "end") {
            auto f = std::move(fields_.back());
            fields_.pop_back();
            if (f.suppressed) return;
            const bool empty = !f.previousResult && out.size() == f.start;
            if (empty && hiddenRuns_ != f.hiddenAtStart) return;
            const auto target = f.oversized ? std::string{} : fieldTarget(f.instruction);
            if (f.dynamic && !target.empty()) {
                add(out, " [Dynamic hyperlink target]");
            } else if (!target.empty() && f.previousResult) {
                add(out, " ("); add(out, outputText(oneLine(target), format_)); add(out, ")");
            } else if (!target.empty()) {
                parts_.package.spend(1 + (out.size() - f.start) / 32);
                auto label = out.substr(f.start);
                out.resize(f.start);
                link(out, std::move(label), target, false);
            } else if (empty) missingField(out, f.instruction);
        }
    }

    void fieldInline(std::string& out, const Node& item, const Part& part, Numbering& lists, bool hidden) {
        parts_.package.spend();
        if (item.word("r") && !options_.hiddenText && styles_.runHidden(item, hidden)) {
            ++hiddenRuns_;
            for (const auto& child : item.children) {
                if (!child.word("fldChar")) continue;
                fieldDelimiter(out, child.attr("fldCharType"));
                if (!fields_.empty()) ++hiddenRuns_;
            }
        } else if (item.word("r") || (wrapper(item) && !item.word("fldSimple"))) {
            for (const auto& child : item.children) fieldInline(out, child, part, lists, hidden);
        } else if (item.is(Ns::Markup, "AlternateContent")) {
            if (const auto* choice = alternate(item, parts_.package)) {
                for (const auto& ch : choice->children) fieldInline(out, ch, part, lists, hidden);
            } else if (fields_.empty() || (fields_.back().separated && !fields_.back().suppressed))
                add(out, "[Unsupported alternate content]");
        } else if (item.word("fldChar")) {
            fieldDelimiter(out, item.attr("fldCharType"));
        } else if (!fields_.empty() && (fields_.back().suppressed || !fields_.back().separated)) {
            auto& f = fields_.back();
            if (item.word("instrText") && !f.suppressed && !f.oversized) {
                if (item.text.size() > 8192 - f.instruction.size()) {
                    f.oversized = true;
                    f.instruction.clear();
                } else add(f.instruction, item.text);
            }
        } else inlineNode(out, item, part, lists, hidden);
    }

    void paragraphInline(std::string& out, const Node& paragraph, const Part& part, Numbering& lists, bool hidden) {
        afterNoteMark_ = false;
        for (auto& f : fields_) f.start = 0;
        for (const auto& item : paragraph.children) fieldInline(out, item, part, lists, hidden);
        for (auto& f : fields_) {
            if (f.separated && !f.suppressed && out.size() > f.start) f.previousResult = true;
        }
    }

    void table(std::string& out, const Node& node, const Part& part, Numbering& lists) {
        std::vector<std::vector<std::string>> rows;
        size_t columns = 0;
        const bool nested = tableDepth_++ != 0;
        const size_t outerBytes = tableBytes_, outerCells = tableCells_;
        std::vector<const Node*> rowNodes;
        collectTableItems(node, "tr", rowNodes, parts_.package);
        const auto format = styles_.table(node.child("tblPr"));
        const auto outerHidden = tableHidden_;
        const auto* grid = node.child("tblGrid");
        const size_t gridColumns = grid ? std::count_if(grid->children.begin(), grid->children.end(),
            [](const Node& item) { return item.word("gridCol"); }) : 0;
        if (gridColumns > 128) invalid("A table has too many columns.");
        std::vector<const Node*> cellNodes;
        for (const auto* row : rowNodes) {
            parts_.package.spend();
            auto& items = rows.emplace_back();
            const auto* props = row->child("trPr");
            size_t column = props ? std::clamp(number(val(props->child("gridBefore")), 0), 0, 128) : 0;
            const size_t after = props ? std::clamp(number(val(props->child("gridAfter")), 0), 0, 128) : 0;
            cellNodes.clear();
            collectTableItems(*row, "tc", cellNodes, parts_.package);
            auto widthOf = [](const Node* cell) {
                const auto* props = cell->child("tcPr");
                return std::clamp(number(props ? val(props->child("gridSpan")) : std::string_view{}, 1), 1, 128);
            };
            size_t rowWidth = column + after;
            for (const auto* cell : cellNodes) rowWidth += widthOf(cell);
            if (rowWidth > 128) invalid("A table has too many columns.");
            columns = std::max(columns, options_.tables ? rowWidth : cellNodes.size());
            tableCells_ = outerCells + rows.size() * columns;
            if (tableCells_ > 250000) invalid("A table exceeds the cell count limit.");
            if (options_.tables) items.resize(column);
            for (const auto* cell : cellNodes) {
                const auto width = widthOf(cell);
                tableHidden_ = format.cell(rows.size() - 1, rowNodes.size(), column, column + width,
                                           std::max(rowWidth, gridColumns));
                if (!tableHidden_) tableHidden_ = outerHidden;
                column += width;
                std::string body;
                story(body, *cell, part, lists);
                tableHidden_ = outerHidden;
                if (body.ends_with("\n\n")) body.resize(body.size() - 2);
                auto& text = items.emplace_back();
                auto appendCell = [&](std::string_view value) {
                    if (value.size() > maxOutput - tableBytes_) invalid("A table exceeds the output limit.");
                    tableBytes_ += value.size();
                    docx::add(text, value);
                };
                parts_.package.spend(1 + body.size() / 32);
                for (size_t i = 0; i < body.size(); ++i) {
                    if ((i & 4095) == 0) parts_.package.checkStop();
                    if (body[i] == '\r' || body[i] == '\n') {
                        if (i + 1 < body.size() && body[i + 1] == '\n') ++i;
                        appendCell(format_ == Format::Markdown && options_.tables ? "<br>" : " / ");
                    } else if (format_ == Format::Markdown && options_.tables && body[i] == '|' &&
                               (i == 0 || body[i - 1] != '\\')) {
                        appendCell("\\|");
                    } else {
                        appendCell(std::string_view(body.data() + i, 1));
                    }
                }
                if (options_.tables) items.resize(items.size() + width - 1);
            }
        }
        tableCells_ = outerCells;
        tableBytes_ = outerBytes;
        --tableDepth_;
        if (!columns) return;
        const std::string_view border = nested && format_ != Format::Markdown ? "¦" : "|";
        for (size_t i = 0; i < rows.size(); ++i) {
            const auto& row = rows[i];
            if (options_.tables) {
                add(out, border);
                for (size_t j = 0; j < columns; ++j) {
                    add(out, " ");
                    if (j < row.size()) add(out, row[j]);
                    add(out, " ");
                    add(out, border);
                }
                add(out, "\n");
                if (i == 0 && format_ == Format::Markdown) {
                    add(out, "|");
                    for (size_t j = 0; j < columns; ++j) add(out, " --- |");
                    add(out, "\n");
                }
            } else {
                for (size_t j = 0; j < row.size(); ++j) {
                    if (j) add(out, "\t");
                    add(out, row[j]);
                }
                add(out, "\n");
            }
        }
        add(out, "\n");
    }

    void inlineNode(std::string& out, const Node& node, const Part& part, Numbering& lists, bool hidden) {
        parts_.package.spend(1 + node.text.size() / 32);
        if (!collecting_ && (node.word("footnoteRef") || node.word("endnoteRef"))) {
            afterNoteMark_ = out.empty();
            return;
        }
        if (afterNoteMark_ && !ignorable(node)) {
            afterNoteMark_ = false;
            // The generated note label already includes a separator.
            if (node.word("tab") && out.empty()) return;
        }
        if (node.word("t")) add(out, outputText(node.text, format_));
        else if (node.ns == Ns::Math)
            add(out, outputText(equationText(node, parts_.package, styles_, hidden, options_.hiddenText), format_));
        else if (node.word("sym")) add(out, outputText(symbolText(node), format_));
        else if (node.word("tab") || node.word("ptab")) add(out, "\t");
        else if (node.word("noBreakHyphen")) add(out, outputText("‑", format_));
        else if (node.word("softHyphen")) add(out, "­");
        else if (node.word("br") || node.word("cr")) {
            if (node.attr("type") == "page") add(out, "\n\n---\n\n");
            else add(out, format_ == Format::Markdown ? "  \n" : "\n");
        } else if (!collecting_ && options_.footnotes && (node.word("footnoteReference") || node.word("endnoteReference"))) {
            add(out, outputText("[Nested " + node.name + " " + std::string(node.attr("id")) + "]", format_));
        } else if (node.word("hyperlink") || node.word("fldSimple")) {
            std::string label;
            const auto before = hiddenRuns_;
            auto outer = std::exchange(fields_, {});
            for (const auto& item : node.children) fieldInline(label, item, part, lists, hidden);
            if (!fields_.empty()) add(label, "[Unterminated field]");
            fields_ = std::move(outer);
            if (label.empty() && (hiddenRuns_ != before || (hidden && !options_.hiddenText))) return;
            if (node.word("fldSimple")) {
                const auto instruction = node.attr("instr");
                if (instruction.size() <= 8192) parts_.package.spend(1 + instruction.size() / 32);
                auto target = fieldTarget(instruction);
                if (label.empty() && target.empty()) missingField(out, instruction);
                else link(out, std::move(label), target, false);
                return;
            }
            const auto* rel = relation(part.relations, node.attr("id", Ns::Rel), "hyperlink");
            std::string target(rel ? rel->target : std::string_view{});
            const auto anchor = node.attr("anchor");
            if (!anchor.empty() && target.find('#') == std::string::npos) {
                if (anchor.size() + 1 + target.size() > 8192) invalid("A hyperlink target exceeds its size limit.");
                target += '#'; target += anchor;
            }
            link(out, std::move(label), target, rel && !rel->external);
        } else if (node.word("drawing") || node.word("pict")) {
            std::string content;
            bool blockEnd = false;
            scanDrawing(content, node, nullptr, nullptr, part, lists, blockEnd);
            if (blockEnd && content.ends_with("\n\n")) content.resize(content.size() - 2);
            add(out, content);
        } else if ((node.word("footnoteReference") || node.word("endnoteReference")) && collecting_ && options_.footnotes) {
            const auto id = number(node.attr("id"));
            const bool end = node.word("endnoteReference");
            if ((end ? end_ : foot_)->contains(id)) {
                const auto label = (end && !foot_->empty() ? "E" : "") + std::to_string((end ? endRefs_ : footRefs_).label(id));
                add(out, format_ == Format::Markdown ? "[^" + label + "]" : "[" + label + "]");
            } else add(out, end ? "[Missing endnote]" : "[Missing footnote]");
        } else if ((node.word("commentRangeStart") || node.word("commentReference")) && collecting_) {
            const auto id = number(node.attr("id"));
            if (comments_->contains(id) && !commentRefs_.ids.contains(id))
                add(out, " [Comment " + std::to_string(commentRefs_.label(id)) + "]");
        } else if (!ignorable(node)) add(out, outputText("[Unsupported inline: " + node.name + "]", format_));
    }

    void link(std::string& out, std::string label, const std::string& target, bool internal) const {
        parts_.package.spend(1 + (label.size() + target.size()) / 32);
        if (target.empty()) { add(out, label); return; }
        const auto display = outputText(oneLine(target), format_);
        if (label.empty()) label = display;
        const auto uri = internal ? std::string{} : urlDestination(target);
        if (format_ == Format::Markdown && !uri.empty() && label.find('\n') == std::string::npos) {
            add(out, "["); add(out, label); add(out, "](<"); add(out, uri); add(out, ">)");
        } else {
            add(out, label);
            if (label != display) {
                add(out, " ("); add(out, display); add(out, ")");
            }
        }
    }

    void scanDrawing(std::string& out, const Node& node, const Node* drawing, const Node* picture,
                     const Part& part, Numbering& lists, bool& blockEnd) {
        parts_.package.spend();
        if (node.is(Ns::Drawing, "inline") || node.is(Ns::Drawing, "anchor"))
            drawing = node.child(Ns::Drawing, "docPr");
        if (node.is(Ns::Picture, "pic")) picture = descendant(node, Ns::Picture, "cNvPr", parts_.package);
        if (node.word("txbxContent")) {
            std::string box;
            story(box, node, part, lists);
            add(out, box);
            blockEnd = box.ends_with("\n\n");
            return;
        }
        if (node.is(Ns::WordShape, "linkedTxbx")) {
            add(out, "[Linked text box]");
            blockEnd = false;
            return;
        }
        if (node.is(Ns::Vml, "textpath")) {
            const auto text = node.attr("string", Ns::Unqualified);
            if (!text.empty()) { add(out, outputText(text, format_)); blockEnd = false; }
            return;
        }
        if (node.is(Ns::DrawingMain, "p")) {
            for (const auto& child : node.children) scanDrawing(out, child, drawing, picture, part, lists, blockEnd);
            add(out, "\n\n");
            blockEnd = true;
            return;
        }
        if (node.is(Ns::DrawingMain, "t") || node.is(Ns::DrawingMain, "br")) {
            add(out, node.name == "t" ? outputText(node.text, format_) : "\n");
            blockEnd = false;
            return;
        }
        if (node.is(Ns::Chart, "chart")) {
            const auto* rel = relation(part.relations, node.attr("id", Ns::Rel), "chart");
            if (rel && !rel->external) {
                const auto& chart = parts_.load(parts_.package.internal(part.path, *rel), "chartSpace", false, Ns::Chart);
                add(out, outputText(chartText(chart.root, parts_.package), format_));
            } else add(out, "[Chart unavailable]");
            blockEnd = false;
            return;
        }
        const bool blip = node.is(Ns::DrawingMain, "blip");
        if (blip || node.is(Ns::Vml, "imagedata")) {
            if (!options_.images) return;
            blockEnd = false;
            auto id = node.attr(blip ? "embed" : "id", Ns::Rel);
            if (id.empty() && blip) id = node.attr("link", Ns::Rel);
            if (id.empty()) { add(out, "[Image without relationship]"); return; }
            const auto* rel = relation(part.relations, id, "image");
            auto path = rel && !rel->external ? parts_.package.internal(part.path, *rel) : std::string{};
            std::string_view name = std::string_view(path).substr(path.rfind('/') + 1);
            const auto original = picture ? picture->attr("name", Ns::Unqualified) : std::string_view{};
            const auto drawingName = drawing ? drawing->attr("name", Ns::Unqualified) : std::string_view{};
            parts_.package.spend(1 + (original.size() + drawingName.size()) / 32);
            if (original.find('.') != std::string_view::npos) name = original;
            else if (drawingName.find('.') != std::string_view::npos) name = drawingName;
            else if (name.empty() && !original.empty()) name = original;
            else if (name.empty() && !drawingName.empty()) name = drawingName;
            else if (name.empty()) name = rel && rel->external ? "external image" : "image";
            auto alt = drawing ? drawing->attr("descr", Ns::Unqualified) : std::string_view{};
            if (alt.empty() && picture) alt = picture->attr("descr", Ns::Unqualified);
            if (alt.empty() && drawing) alt = drawing->attr("title", Ns::Unqualified);
            add(out, outputText("[OBRÁZEK: ", format_));
            add(out, outputText(oneLine(name), format_));
            if (options_.imageAlt && !alt.empty()) {
                add(out, " — ");
                add(out, outputText(oneLine(alt), format_));
            }
            add(out, outputText("]", format_));
            return;
        }
        if (node.is(Ns::Markup, "AlternateContent")) {
            if (const auto* choice = alternate(node, parts_.package))
                scanDrawing(out, *choice, drawing, picture, part, lists, blockEnd);
            else { add(out, "[Unsupported alternate graphic]"); blockEnd = false; }
            return;
        }
        if (node.is(Ns::DrawingMain, "graphicData")) {
            const auto uri = node.attr("uri", Ns::Unqualified);
            if (uri != "http://schemas.openxmlformats.org/drawingml/2006/picture" &&
                uri != "http://purl.oclc.org/ooxml/drawingml/picture" &&
                uri != "http://schemas.openxmlformats.org/drawingml/2006/chart" &&
                uri != "http://purl.oclc.org/ooxml/drawingml/chart" &&
                uri != "http://schemas.microsoft.com/office/word/2010/wordprocessingShape" &&
                uri != "http://schemas.microsoft.com/office/word/2010/wordprocessingGroup") {
                add(out, outputText("[Graphic: " + oneLine(uri) + "]", format_));
                blockEnd = false;
            }
        }
        for (const auto& item : node.children) scanDrawing(out, item, drawing, picture, part, lists, blockEnd);
    }

    std::unordered_map<const Part*, std::string> headers_;
    std::optional<bool> tableHidden_;
    size_t hiddenRuns_ = 0;
    size_t tableDepth_ = 0, tableBytes_ = 0, tableCells_ = 0;
    Parts& parts_;
    const Options& options_;
    Format format_;
    const Styles& styles_;
    Numbering numbering_;
    const Notes* foot_ = nullptr;
    const Notes* end_ = nullptr;
    const Notes* comments_ = nullptr;
    References footRefs_, endRefs_;
    References commentRefs_;
    bool collecting_ = true;
    bool afterNoteMark_ = false;
};

}

Document read(const std::filesystem::path& path, const Options& options, std::stop_token stop) {
    Parts parts(path, stop);
    const auto* body = parts.main->root.child("body");
    if (!body) invalid("The Word document has no body.");
    const auto* stylePart = parts.related("styles", "styles");
    const auto* numbering = parts.related("numbering", "numbering");
    const auto* footnotes = options.footnotes ? parts.related("footnotes", "footnotes", true) : nullptr;
    const auto* endnotes = options.footnotes ? parts.related("endnotes", "endnotes", true) : nullptr;
    const auto* comments = options.comments ? parts.related("comments", "comments", true) : nullptr;
    const auto* meta = options.metadata ? parts.metadata() : nullptr;
    const auto* settings = options.headers ? parts.related("settings", "settings") : nullptr;
    const bool even = settings && enabled(settings->root.child("evenAndOddHeaders"));
    const auto sections = split(parts, *body, options.headers);
    const Styles styles(stylePart ? &stylePart->root : nullptr, parts.package);
    const Numbering definitions(numbering ? &numbering->root : nullptr, styles, parts.package);
    auto render = [&](Format format) {
        return Renderer(parts, options, format, styles, definitions).document(*body, sections, meta, footnotes, endnotes, comments, even);
    };
    return {render(Format::Preview), render(Format::Text), render(Format::Markdown)};
}

}
