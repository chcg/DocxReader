#include "numbering.h"

#include <algorithm>
#include <charconv>

namespace docx {
namespace {

int namedHeading(std::string_view name) {
    std::string lower;
    for (unsigned char c : name) {
        if (c == ' ' || c == '_' || c == '-') continue;
        if (lower.size() == 8) return -1;
        lower += static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
    }
    for (const auto prefix : {std::string_view("heading"), std::string_view("nadpis")}) {
        if (lower.starts_with(prefix) && lower.size() == prefix.size() + 1 &&
            lower.back() >= '1' && lower.back() <= '9') return lower.back() - '0' - 1;
    }
    return -1;
}

void applyProperties(ParagraphStyle& style, const Node* props) {
    if (!props) return;
    if (const auto* outline = props->child("outlineLvl"); outline && style.heading < 0)
        style.heading = number(val(outline));
    if (const auto* nums = props->child("numPr")) {
        if (style.num < 0) style.num = number(val(nums->child("numId")));
        if (style.level < 0) style.level = number(val(nums->child("ilvl")));
    }
}

}

int number(std::string_view text, int fallback) {
    if (text.empty()) return fallback;
    int value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size() ? value : fallback;
}

std::string_view val(const Node* node) { return node ? node->attr("val") : std::string_view{}; }

namespace {
bool isOn(const Node* flag) {
    const auto value = val(flag);
    return flag && value != "0" && value != "off" && value != "false";
}
const Node* vanish(const Node* props) { return props ? props->child("vanish") : nullptr; }
}

Styles::Styles(const Node* styles, Package& package) : package_(package) {
    if (!styles) return;
    if (const auto* defaults = styles->child("docDefaults")) {
        const auto* runs = defaults->child("rPrDefault");
        defaultHidden_ = isOn(vanish(runs ? runs->child("rPr") : nullptr));
    }
    for (const auto& node : styles->children) {
        package_.spend(1 + node.children.size());
        if (!node.word("style")) continue;
        const auto id = node.attr("styleId");
        const auto base = val(node.child("basedOn"));
        if (id.size() > 1024 || base.size() > 1024) invalid("A style identifier exceeds its size limit.");
        const auto type = node.attr("type");
        const auto flag = node.attr("default");
        const bool isDefault = flag == "1" || flag == "true" || flag == "on";
        if (!id.empty() && type == "numbering") {
            numberingStyles_.emplace(id, &node);
            continue;
        }
        if (!id.empty() && type == "table") {
            TableStyle item{};
            item.base = base;
            if (const auto* v = vanish(node.child("rPr"))) item.format.hidden[0] = isOn(v);
            if (const auto* props = node.child("tblPr")) {
                item.format.rowBand = number(val(props->child("tblStyleRowBandSize")), 0);
                item.format.columnBand = number(val(props->child("tblStyleColBandSize")), 0);
            }
            constexpr std::array regions{"band1Horz", "band2Horz", "band1Vert", "band2Vert",
                "firstCol", "lastCol", "firstRow", "lastRow", "nwCell", "neCell", "swCell", "seCell"};
            for (const auto& region : node.children) {
                if (!region.word("tblStylePr")) continue;
                const auto name = region.attr("type");
                const auto it = std::find(regions.begin(), regions.end(), name);
                if (it != regions.end())
                    if (const auto* v = vanish(region.child("rPr")))
                        item.format.hidden[1 + (it - regions.begin())] = isOn(v);
            }
            tableStyles_.emplace(id, item);
            if (isDefault) defaultTable_ = id;
            continue;
        }
        if (id.empty() || (type != "character" && type != "paragraph")) continue;
        Style item;
        item.base = base;
        item.toggleHidden = isOn(vanish(node.child("rPr")));
        applyProperties(item.properties, node.child("pPr"));
        item.named = namedHeading(id);
        if (item.named < 0) item.named = namedHeading(val(node.child("name")));
        (type == "character" ? characterStyles_ : paragraphStyles_).emplace(id, item);
        if (isDefault)
            (type == "character" ? defaultCharacter_ : defaultParagraph_) = id;
    }
}

int Styles::numberingStyle(std::string_view id) const {
    for (unsigned depth = 0; !id.empty() && depth < 32; ++depth) {
        package_.spend(1 + id.size() / 32);
        const auto found = numberingStyles_.find(id);
        if (found == numberingStyles_.end()) break;
        const auto* props = found->second->child("pPr");
        const auto* num = props ? props->child("numPr") : nullptr;
        if (num && num->child("numId")) return number(val(num->child("numId")));
        id = val(found->second->child("basedOn"));
    }
    invalid("Unresolved numbering style link.");
}

Styles::Table Styles::table(const Node* props) const {
    Table result;
    auto id = props ? val(props->child("tblStyle")) : std::string_view{};
    if (id.empty()) id = defaultTable_;
    if (props) {
        result.rowBand = number(val(props->child("tblStyleRowBandSize")), 0);
        result.columnBand = number(val(props->child("tblStyleColBandSize")), 0);
        if (const auto* look = props->child("tblLook")) {
            result.look = 0;
            bool named = false;
            unsigned bit = 0x20;
            for (auto name : {"firstRow", "lastRow", "firstColumn", "lastColumn", "noHBand", "noVBand"}) {
                const auto value = look->attr(name);
                if (!value.empty()) {
                    named = true;
                    if (value == "1" || value == "true" || value == "on") result.look |= bit;
                    else result.look &= ~bit;
                }
                bit <<= 1;
            }
            const auto mask = val(look);
            if (!named && !mask.empty()) {
                const auto [end, ec] = std::from_chars(mask.data(), mask.data() + mask.size(), result.look, 16);
                if (ec != std::errc{} || end != mask.data() + mask.size()) invalid("Invalid table look.");
            }
        }
    }
    for (unsigned depth = 0; !id.empty(); ++depth) {
        if (depth == 32 || id.size() > 1024) invalid("Table style inheritance exceeds its limit.");
        package_.spend(1 + id.size() / 32);
        const auto found = tableStyles_.find(id);
        if (found == tableStyles_.end()) break;
        const auto& format = found->second.format;
        for (size_t i = 0; i < result.hidden.size(); ++i)
            if (!result.hidden[i]) result.hidden[i] = format.hidden[i];
        if (result.rowBand <= 0) result.rowBand = format.rowBand;
        if (result.columnBand <= 0) result.columnBand = format.columnBand;
        id = found->second.base;
    }
    return result;
}

std::optional<bool> Styles::Table::cell(size_t row, size_t rows, size_t col, size_t endCol, size_t columns) const {
    const bool firstRow = (look & 0x20) && !row, lastRow = (look & 0x40) && row + 1 == rows;
    const bool firstCol = (look & 0x80) && !col, lastCol = (look & 0x100) && endCol == columns;
    auto value = hidden[0];
    auto apply = [&](size_t region) { if (hidden[region]) value = hidden[region]; };
    if (!(look & 0x200) && !firstRow && !lastRow)
        apply(1 + ((row - bool(look & 0x20)) / std::max(1, rowBand)) % 2);
    if (!(look & 0x400) && !firstCol && !lastCol)
        apply(3 + ((col - bool(look & 0x80)) / std::max(1, columnBand)) % 2);
    if (firstCol) apply(5);
    if (lastCol) apply(6);
    if (firstRow) apply(7);
    if (lastRow) apply(8);
    if (firstRow && firstCol) apply(9);
    if (firstRow && lastCol) apply(10);
    if (lastRow && firstCol) apply(11);
    if (lastRow && lastCol) apply(12);
    return value;
}

ParagraphStyle Styles::paragraph(const Node& paragraph, std::optional<bool> tableHidden) const {
    ParagraphStyle result;
    const auto* props = paragraph.child("pPr");
    applyProperties(result, props);
    auto id = props ? val(props->child("pStyle")) : std::string_view{};
    if (id.empty()) id = defaultParagraph_;
    if (id.size() > 1024) invalid("A style identifier exceeds its size limit.");
    result.styleId = id;
    result.hidden = tableHidden.value_or(defaultHidden_);
    int fallback = -1;
    for (unsigned depth = 0; !id.empty() && depth < 32; ++depth) {
        package_.spend(1 + id.size() / 32);
        const auto found = paragraphStyles_.find(id);
        if (found == paragraphStyles_.end()) {
            if (fallback < 0) fallback = namedHeading(id);
            id = {};
            break;
        }
        const auto& item = found->second;
        if (fallback < 0) fallback = item.named;
        if (result.heading < 0) result.heading = item.properties.heading;
        if (result.num < 0) result.num = item.properties.num;
        if (result.level < 0) result.level = item.properties.level;
        result.hidden ^= item.toggleHidden;
        id = item.base;
    }
    if (!id.empty()) invalid("Paragraph style inheritance exceeds its limit.");
    if (result.heading < 0) result.heading = fallback;
    return result;
}

bool Styles::runHidden(const Node& run, bool hidden) const {
    const auto* props = run.child("rPr");
    if (const auto* direct = vanish(props)) return isOn(direct);
    auto id = props ? val(props->child("rStyle")) : std::string_view{};
    if (id.empty()) id = defaultCharacter_;
    if (id.size() > 1024) invalid("A style identifier exceeds its size limit.");
    for (unsigned depth = 0; !id.empty() && depth < 32; ++depth) {
        package_.spend(1 + id.size() / 32);
        const auto found = characterStyles_.find(id);
        if (found == characterStyles_.end()) return hidden;
        hidden ^= found->second.toggleHidden;
        id = found->second.base;
    }
    if (!id.empty()) invalid("Character style inheritance exceeds its limit.");
    return hidden;
}

Numbering::Level Numbering::levelFrom(const Node& node) {
    Level level;
    level.start = std::clamp(number(val(node.child("start")), 1), 0, 1000000);
    level.restart = number(val(node.child("lvlRestart")));
    if (const auto fmt = val(node.child("numFmt")); !fmt.empty()) level.format = fmt;
    level.styleId = val(node.child("pStyle"));
    if (const auto* pattern = node.child("lvlText")) {
        if (val(pattern).size() > 512) invalid("An OOXML list label exceeds its size limit.");
        level.pattern = val(pattern);
    }
    const auto suffix = val(node.child("suff"));
    if (suffix == "nothing") level.suffix = {};
    level.legal = node.child("isLgl") && val(node.child("isLgl")) != "0" && val(node.child("isLgl")) != "false";
    if (level.format.size() > 256 || level.styleId.size() > 1024) invalid("A list identifier exceeds its size limit.");
    return level;
}

Numbering::Numbering(const Node* definitions, const Styles& styles, const Package& package) {
    if (!definitions) return;
    auto prepared = std::make_shared<Definitions>();
    std::unordered_map<int, Instance> abstracts;
    std::unordered_map<int, int> styleLinks;
    std::unordered_map<int, const Node*> instances;
    for (const auto& node : definitions->children) {
        package.spend(1 + node.children.size());
        if (node.word("abstractNum")) {
            const auto id = number(node.attr("abstractNumId"));
            if (id < 0) continue;
            auto& entry = abstracts[id];
            if (const auto* link = node.child("numStyleLink"))
                styleLinks.emplace(id, styles.numberingStyle(val(link)));
            for (const auto& child : node.children) {
                const auto index = number(child.attr("ilvl"));
                if (child.word("lvl") && index >= 0 && index < 9) entry.levels[index] = levelFrom(child);
            }
        } else if (node.word("num")) {
            const auto id = number(node.attr("numId"));
            if (id > 0) instances.emplace(id, &node);
        }
        if (abstracts.size() + instances.size() > 4096) invalid("The DOCX has too many list definitions.");
    }
    auto resolve = [&](auto&& self, int id, unsigned depth) -> const Instance& {
        if (const auto ready = prepared->find(id); ready != prepared->end()) return ready->second;
        if (depth >= 32) invalid("Numbering style links exceed their nesting limit.");
        const auto source = instances.find(id);
        if (source == instances.end()) invalid("Missing linked numbering instance.");
        const auto* definition = source->second;
        package.spend(1 + definition->children.size());
        const auto abstractId = number(val(definition->child("abstractNumId")));
        Instance entry;
        if (const auto link = styleLinks.find(abstractId); link != styleLinks.end())
            entry = self(self, link->second, depth + 1);
        else if (const auto it = abstracts.find(abstractId); it != abstracts.end()) entry = it->second;
        else invalid("Unresolved abstract numbering definition.");
        for (const auto& child : definition->children) {
            const auto index = number(child.attr("ilvl"));
            if (!child.word("lvlOverride") || index < 0 || index >= 9) continue;
            auto& level = entry.levels[index];
            if (const auto* replacement = child.child("lvl")) level = levelFrom(*replacement);
            if (const auto* start = child.child("startOverride"))
                level.start = std::clamp(number(val(start), level.start), 0, 1000000);
        }
        return prepared->emplace(id, entry).first->second;
    };
    for (const auto& item : instances) resolve(resolve, item.first, 0);
    instances_ = std::move(prepared);
}

std::string Numbering::formatNumber(int value, std::string_view format) {
    if ((format == "lowerLetter" || format == "upperLetter") && value > 0 && value <= 702) {
        const char start = format == "lowerLetter" ? 'a' : 'A';
        return std::string((value - 1) / 26 + 1, static_cast<char>(start + (value - 1) % 26));
    }
    if ((format == "lowerRoman" || format == "upperRoman") && value > 0 && value < 4000) {
        static constexpr std::pair<int, std::string_view> numerals[] = {
            {1000, "M"}, {900, "CM"}, {500, "D"}, {400, "CD"}, {100, "C"}, {90, "XC"},
            {50, "L"}, {40, "XL"}, {10, "X"}, {9, "IX"}, {5, "V"}, {4, "IV"}, {1, "I"}
        };
        std::string result;
        for (const auto& [amount, token] : numerals) {
            for (; value >= amount; value -= amount) result += token;
        }
        if (format == "lowerRoman") for (char& c : result) c += 'a' - 'A';
        return result;
    }
    if (format == "decimalEnclosedCircle" && value >= 0 && value <= 50) {
        const wchar_t code = static_cast<wchar_t>(value == 0 ? 0x24ea : value <= 20 ? 0x245f + value :
                                                  value <= 35 ? 0x3251 + value - 21 : 0x32b1 + value - 36);
        return narrow(std::wstring_view(&code, 1));
    }
    if (format != "decimal" && format != "decimalZero")
        return "[" + std::string(format) + " " + std::to_string(value) + "]";
    return (format == "decimalZero" && value < 10 ? "0" : "") + std::to_string(value);
}

std::string Numbering::label(int num, int level, std::string_view styleId) {
    if (num <= 0) return {};
    if (!instances_) return "[Unresolved list " + std::to_string(num) + "] ";
    const auto found = instances_->find(num);
    if (found == instances_->end()) return "[Unresolved list " + std::to_string(num) + "] ";
    const auto& levels = found->second.levels;
    if (level < 0 && !styleId.empty()) {
        const auto style = std::find_if(levels.begin(), levels.end(), [&](const Level& candidate) {
            return candidate.styleId == styleId;
        });
        if (style != levels.end()) level = static_cast<int>(style - levels.begin());
    }
    level = std::clamp(level, 0, 8);
    auto& counts = counts_.try_emplace(num, std::array{-1, -1, -1, -1, -1, -1, -1, -1, -1}).first->second;
    for (int lower = level + 1; lower < 9; ++lower) {
        const int restart = levels[lower].restart;
        if (restart != 0 && level <= (restart > 0 ? restart - 1 : lower - 1)) counts[lower] = -1;
    }
    const auto& current = levels[level];
    counts[level] = counts[level] < 0 ? current.start : counts[level] + 1;
    std::string result(level * 4, ' ');
    if (current.format == "bullet") return result + "- ";
    if (current.format == "none") return result;
    const char fallback[] = {'%', static_cast<char>('1' + level), '.'};
    const auto pattern = current.pattern.value_or(std::string_view(fallback, 3));
    if (pattern.empty()) return result;
    for (size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] == '%' && i + 1 < pattern.size() && pattern[i + 1] >= '1' && pattern[i + 1] <= '9') {
            const auto index = pattern[++i] - '1';
            result += formatNumber(counts[index] < 0 ? levels[index].start : counts[index],
                                   current.legal ? "decimal" : levels[index].format);
        } else {
            result += pattern[i];
        }
    }
    result += current.suffix;
    return result;
}

}
