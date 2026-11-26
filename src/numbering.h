#pragma once

#include "package.h"
#include <array>
#include <memory>
#include <type_traits>

namespace docx {

struct ParagraphStyle {
    int heading = -1;
    int num = -1;
    int level = -1;
    std::string_view styleId;
    bool hidden = false;
};

class Styles {
public:
    Styles(const Node* styles, Package& package);
    int numberingStyle(std::string_view id) const;
    bool runHidden(const Node& run, bool paragraphHidden) const;
    ParagraphStyle paragraph(const Node& paragraph, std::optional<bool> tableHidden) const;

    struct Table {
        // Base formatting followed by the conditional regions in Word's precedence order.
        std::array<std::optional<bool>, 13> hidden{};
        int rowBand = 0, columnBand = 0;
        unsigned look = 0x04a0;
        std::optional<bool> cell(size_t row, size_t rows, size_t col, size_t endCol,
                                 size_t columns) const;
    };
    Table table(const Node* props) const;

private:
    struct Style {
        ParagraphStyle properties;
        std::string_view base;
        int named = -1;
        bool toggleHidden = false;
    };
    std::unordered_map<std::string_view, Style> paragraphStyles_, characterStyles_;
    struct TableStyle { Table format; std::string_view base; };
    std::unordered_map<std::string_view, TableStyle> tableStyles_;
    std::unordered_map<std::string_view, const Node*> numberingStyles_;
    std::string_view defaultParagraph_, defaultCharacter_, defaultTable_;
    Package& package_;
    bool defaultHidden_ = false;
};

class Numbering {
public:
    Numbering(const Node* definitions, const Styles& styles, const Package& package);
    std::string label(int num, int level, std::string_view styleId);
    Numbering independent() const { return Numbering(instances_); }

private:
    struct Level {
        int start = 1;
        int restart = -1;
        std::string_view format = "decimal";
        std::optional<std::string_view> pattern;
        std::string_view styleId;
        std::string_view suffix = " ";
        bool legal = false;
    };
    static_assert(std::is_trivially_copyable_v<Level>, "List instances must only borrow immutable definition text.");
    struct Instance { std::array<Level, 9> levels; };
    using Definitions = std::unordered_map<int, Instance>;
    explicit Numbering(std::shared_ptr<const Definitions> definitions) : instances_(std::move(definitions)) {}

    static Level levelFrom(const Node& node);
    static std::string formatNumber(int number, std::string_view format);
    std::shared_ptr<const Definitions> instances_;
    std::unordered_map<int, std::array<int, 9>> counts_;
};

int number(std::string_view text, int fallback = -1);
std::string_view val(const Node* node);

}
