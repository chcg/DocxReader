#pragma once

#include <filesystem>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>

namespace docx {

struct Options {
    bool images = true;
    bool imageAlt = false;
    bool markdownHeadings = true;
    bool tables = true;
    bool headers = true;
    bool footnotes = true;
    bool metadata = false;
    bool comments = false;
    bool hiddenText = false;
};

struct Document {
    std::string preview;
    std::string text;
    std::string markdown;
};

Document read(const std::filesystem::path& path, const Options& options = {}, std::stop_token stop = {});
std::filesystem::path localPath(const std::filesystem::path& path);
std::shared_ptr<void> guardSource(const std::filesystem::path& path);
void checkArchiveSize(const std::shared_ptr<void>& source);
void exportNew(const std::filesystem::path& path, const std::string& text, bool markdown);
std::wstring widen(std::string_view utf8);
std::string narrow(std::wstring_view wide);

}
