#pragma once
#include "numbering.h"

namespace docx {
std::string equationText(const Node& root, Package& package, const Styles& styles, bool hidden, bool showHidden);
std::string symbolText(const Node& symbol);
std::string chartText(const Node& root, Package& package);
}
