#pragma once

#include "document.h"
#include "miniz.h"
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace docx {

constexpr size_t MiB = 1024 * 1024;
constexpr size_t maxOutput = 8 * MiB;

[[noreturn]] inline void invalid(const char* reason) { throw std::runtime_error(reason); }

struct Directory { size_t offset, size; unsigned count; };
Directory canonicalDirectory(std::vector<unsigned char>& bytes);

enum class Ns {
    Other, Unqualified, Word, Rel, Package, Types, Drawing, DrawingMain, Picture, Vml, Markup,
    Core, Dublin, DublinTerms, Math, Chart, NamespaceDeclaration, WordShape, WordGroup
};

struct Attribute {
    Ns ns;
    std::string name;
    std::string value;
};

class Package;
struct Node {
    const Package* package = nullptr;
    Ns ns = Ns::Other;
    bool supportedChoice = false;
    std::string name;
    std::string text;
    std::vector<Attribute> attributes;
    std::vector<Node> children;

    bool is(Ns space, std::string_view local) const { return ns == space && name == local; }
    bool word(std::string_view local) const { return is(Ns::Word, local); }
    const Node* child(Ns space, std::string_view local) const;
    const Node* child(std::string_view local) const { return child(Ns::Word, local); }
    std::string_view attr(std::string_view local, Ns space = Ns::Word) const;
};

struct Relationship {
    std::string type;
    std::string target;
    bool external = false;
};

using Relations = std::unordered_map<std::string, Relationship>;

class Package {
public:
    Package(const std::filesystem::path& path, std::stop_token stop);
    ~Package();
    Package(const Package&) = delete;
    Package& operator=(const Package&) = delete;

    Node xml(const std::string& part);
    std::vector<unsigned char> partBytes(const std::string& part);
    std::optional<std::string> htmlText(const std::string& part);
    std::string contentType(const std::string& part) const;
    Relations relations(const std::string& part);
    std::string internal(const std::string& source, const Relationship& rel) const;
    std::string mainPart();
    void spend(size_t units = 1) const {
        checkStop();
        if (units > remainingWork_) invalid("The document exceeds the rendering work limit.");
        remainingWork_ -= units;
    }
    void checkStop() const { if (stop_.stop_requested()) invalid("Document loading was cancelled."); }

private:
    std::vector<unsigned char> bytes_;
    mz_zip_archive zip_{};
    std::unordered_map<std::string, mz_uint> entries_;
    mutable size_t remainingWork_ = 8 * MiB;
    std::unordered_map<std::string, std::string> overrideTypes_, defaultTypes_;
    size_t xmlBytes_ = 0;
    size_t xmlNodes_ = 0;
    std::stop_token stop_;
};

const Relationship* relation(const Relations& relations, std::string_view id, std::string_view type);
std::string relatedPart(Package& pkg, const std::string& source, const Relations& relations,
                        std::string_view type);

}
