#include "rich_text.h"
#include <charconv>
#include <map>

namespace docx {
namespace {

void append(std::string& out, std::string_view value, Package& package) {
    package.spend(1 + value.size() / 32);
    if (value.size() > maxOutput - out.size()) invalid("Rich text exceeds the output limit.");
    out += value;
}

// Use ordinary notation only where the operator is known. Other OMML
// constructs retain named arguments and properties in a labelled expression.
void math(std::string& out, const Node& n, Package& pkg, const Styles& styles, bool hidden, bool show) {
    pkg.spend();
    auto put = [&](std::string_view s) { append(out, s, pkg); };
    auto children = [&] { for (const auto& ch : n.children) math(out, ch, pkg, styles, hidden, show); };
    auto argument = [&](std::string_view role) {
        put("(");
        if (const auto* a = n.child(Ns::Math, role))
            for (const auto& ch : a->children) math(out, ch, pkg, styles, hidden, show);
        else put("[missing argument]");
        put(")");
    };
    if (n.is(Ns::Math, "t") || n.word("t")) { put(n.text); return; }
    if (n.is(Ns::Math, "r") || n.word("r")) {
        if (show || !styles.runHidden(n, hidden)) children();
    } else if (n.is(Ns::Math, "rPr") || n.word("rPr") || n.is(Ns::Math, "ctrlPr")) {
        return;
    } else if (n.is(Ns::Math, "oMathPara") || n.is(Ns::Math, "oMath")) {
        children();
    } else if (n.is(Ns::Math, "f")) {
        const auto* props = n.child(Ns::Math, "fPr");
        const auto* type = props ? props->child(Ns::Math, "type") : nullptr;
        const bool stack = type && type->attr("val", Ns::Math) == "noBar";
        if (stack) put("[stack ");
        argument("num"); put(stack ? " above " : "/"); argument("den");
        if (stack) put("]");
    } else if (n.is(Ns::Math, "sSup") || n.is(Ns::Math, "sSub") || n.is(Ns::Math, "sSubSup")) {
        argument("e");
        if (n.name != "sSup") { put("_"); argument("sub"); }
        if (n.name != "sSub") { put("^"); argument("sup"); }
    } else if (n.is(Ns::Math, "rad")) {
        const auto* degree = n.child(Ns::Math, "deg");
        const auto* props = n.child(Ns::Math, "radPr");
        const auto* hide = props ? props->child(Ns::Math, "degHide") : nullptr;
        const bool implicit = hide && hide->attr("val", Ns::Math) != "0" && hide->attr("val", Ns::Math) != "false";
        if (degree && !degree->children.empty() && !implicit) { put("root"); argument("deg"); }
        else put("sqrt");
        argument("e");
    } else {
        put("["); put(n.name);
        for (const auto& a : n.attributes) if (a.ns != Ns::NamespaceDeclaration) {
            put(" "); put(a.name); put("="); put(a.value);
        }
        if (!n.text.empty()) { put(" "); put(n.text); }
        if (!n.children.empty()) { put(" "); children(); }
        put("]");
    }
}

void chartStrings(std::string& out, const Node& n, Package& pkg) {
    pkg.spend();
    if (n.is(Ns::DrawingMain, "t") || n.is(Ns::Chart, "v")) append(out, n.text, pkg);
    else {
        if (n.is(Ns::DrawingMain, "p") && !out.empty()) append(out, "\n", pkg);
        for (const auto& ch : n.children) chartStrings(out, ch, pkg);
    }
}

using Points = std::map<int, std::array<std::string, 2>>;
void chartPoints(Points& points, const Node& n, unsigned column, Package& pkg) {
    pkg.spend();
    if (n.is(Ns::Chart, "pt")) {
        const auto index = number(n.attr("idx", Ns::Unqualified));
        if (index < 0) invalid("Invalid chart point index.");
        auto& dest = points[index][column];
        if (!dest.empty()) append(dest, " / ", pkg); // multi-level categories
        chartStrings(dest, n, pkg);
        return;
    }
    for (const auto& ch : n.children) chartPoints(points, ch, column, pkg);
}

void chartItems(std::string& out, const Node& n, Package& pkg) {
    pkg.spend();
    auto put = [&](std::string_view s) { append(out, s, pkg); };
    if (n.is(Ns::Chart, "ser")) {
        if (const auto* name = n.child(Ns::Chart, "tx")) {
            put("\n"); chartStrings(out, *name, pkg);
        }
        Points points;
        for (const auto& ch : n.children) {
            if (ch.is(Ns::Chart, "cat") || ch.is(Ns::Chart, "xVal")) chartPoints(points, ch, 0, pkg);
            if (ch.is(Ns::Chart, "val") || ch.is(Ns::Chart, "yVal")) chartPoints(points, ch, 1, pkg);
        }
        for (const auto& [index, pair] : points) {
            put("\n");
            if (pair[0].empty()) put("#" + std::to_string(index + 1LL));
            else put(pair[0]);
            put(": "); put(pair[1].empty() ? "[missing value]" : pair[1]);
        }
        if (points.empty()) put("\n[Series without cached values]");
        for (const auto& ch : n.children) {
            if (ch.is(Ns::Chart, "bubbleSize") || ch.is(Ns::Chart, "dLbls") || ch.is(Ns::Chart, "trendline")) {
                put("\n["); put(ch.name); put("]");
                Points extra;
                if (ch.name == "bubbleSize") chartPoints(extra, ch, 1, pkg);
                for (const auto& [index, point] : extra) {
                    put(" #"); put(std::to_string(index + 1LL)); put("="); put(point[1]);
                }
                if (extra.empty()) {
                    std::string label;
                    chartStrings(label, ch, pkg);
                    if (!label.empty()) { put(" "); put(label); }
                }
            }
        }
    } else if (n.is(Ns::Chart, "title") || n.is(Ns::Chart, "dLbls")) {
        put("\n"); chartStrings(out, n, pkg);
    } else {
        for (const auto& ch : n.children) chartItems(out, ch, pkg);
    }
}
}

std::string equationText(const Node& root, Package& package, const Styles& styles, bool hidden, bool showHidden) {
    std::string out;
    math(out, root, package, styles, hidden, showHidden);
    return out;
}

std::string symbolText(const Node& node) {
    const auto font = node.attr("font"), code = node.attr("char");
    unsigned value{};
    const auto parsed = std::from_chars(code.data(), code.data() + code.size(), value, 16);
    if (parsed.ec == std::errc{} && parsed.ptr == code.data() + code.size() &&
        (font == "Symbol" || font == "symbol")) {
        if (value >= 0xf000 && value <= 0xf0ff) value -= 0xf000;
        constexpr std::wstring_view lower = L"αβχδεφγηιϕκλμνοπθρστυϖωξψζ", upper = L"ΑΒΧΔΕΦΓΗΙϑΚΛΜΝΟΠΘΡΣΤΥςΩΞΨΖ";
        if (value >= 'a' && value <= 'z') return narrow(lower.substr(value - 'a', 1));
        if (value >= 'A' && value <= 'Z') return narrow(upper.substr(value - 'A', 1));
    }
    return "[Symbol " + std::string(font) + " U+" + std::string(code) + "]";
}

std::string chartText(const Node& root, Package& package) {
    const auto* chart = root.child(Ns::Chart, "chart");
    std::string out = "[Graf";
    const auto* title = chart ? chart->child(Ns::Chart, "title") : nullptr;
    if (title) {
        append(out, ": ", package);
        std::string label;
        chartStrings(label, *title, package);
        append(out, label, package);
    }
    append(out, "]", package);
    if (chart) for (const auto& ch : chart->children) if (&ch != title) chartItems(out, ch, package);
    if (root.child(Ns::Chart, "externalData")) append(out, "\n[Chart uses cached data]", package);
    if (root.child(Ns::Chart, "userShapes")) append(out, "\n[Additional chart drawings]", package);
    return out;
}
}
