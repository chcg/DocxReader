#include "package.h"

#include <windows.h>
#include <winternl.h>
#include <winioctl.h>
#include <shlwapi.h>
#include <xmllite.h>
#include <algorithm>
#include <array>
#include <climits>
#include <memory>
#include <utility>

namespace docx {
namespace {

constexpr size_t maxArchive = 64 * MiB;
constexpr size_t maxPart = 12 * MiB;
constexpr size_t maxXml = 24 * MiB;
constexpr size_t maxNodes = 260000;

std::string decode(std::string_view segment);

struct CloseFile {
    void operator()(void* handle) const { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
};
using FileHandle = std::unique_ptr<void, CloseFile>;

template<class T> struct Release {
    void operator()(T* pointer) const { if (pointer) pointer->Release(); }
};

std::wstring extended(const std::filesystem::path& path) { return L"\\\\?\\" + path.native(); }

std::string lowerAscii(std::string_view value) {
    std::string result(value);
    for (char& c : result) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    }
    return result;
}

bool safeSegment(std::string_view component) {
    return !component.empty() && component != "." && component != ".." &&
           std::none_of(component.begin(), component.end(), [](unsigned char c) {
               return c < 32 || c == 127 || c == '\\' || c == ':' || c == '/' || c == '?' || c == '#';
           });
}

bool safeEntry(std::string_view name) {
    if (name.empty() || name.size() > 1024) return false;
    widen(name);
    while (!name.empty()) {
        const auto slash = name.find('/');
        const auto segment = name.substr(0, slash);
        if (!safeSegment(segment) || !safeSegment(decode(segment))) return false;
        if (slash == std::string_view::npos) break;
        name.remove_prefix(slash + 1);
    }
    return true;
}

unsigned little(const std::vector<unsigned char>& bytes, size_t at, unsigned count) {
    unsigned result = 0;
    for (unsigned i = 0; i < count; ++i) result |= unsigned(bytes[at + i]) << (8 * i);
    return result;
}

FileHandle openRelative(HANDLE directory, std::wstring_view name, ACCESS_MASK access,
                        ULONG share, ULONG disposition, ULONG options) {
    const auto length = static_cast<USHORT>(name.size() * sizeof(wchar_t));
    UNICODE_STRING leaf{length, length, const_cast<wchar_t*>(name.data())};
    OBJECT_ATTRIBUTES attributes{};
    InitializeObjectAttributes(&attributes, &leaf, OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE, directory, nullptr);
    IO_STATUS_BLOCK io{};
    HANDLE result = nullptr;
    if (NtCreateFile(&result, access | SYNCHRONIZE, &attributes, &io, nullptr, FILE_ATTRIBUTE_NORMAL,
                     share, disposition, options | FILE_SYNCHRONOUS_IO_NONALERT | FILE_OPEN_REPARSE_POINT,
                     nullptr, 0) < 0) return {};
    return FileHandle(result);
}

void regularHandle(HANDLE handle, bool directory) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)) ||
        static_cast<bool>(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory)
        invalid("Invalid local file or directory.");
}

FileHandle parentDirectory(const std::filesystem::path& path) {
    FileHandle directory(CreateFileW(extended(path.root_path()).c_str(), FILE_TRAVERSE | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (directory.get() == INVALID_HANDLE_VALUE) invalid("Cannot open the source volume.");
    IO_STATUS_BLOCK io{};
    FILE_FS_DEVICE_INFORMATION device{};
    if (NtQueryVolumeInformationFile(directory.get(), &io, &device, sizeof(device), FileFsDeviceInformation) < 0 ||
        device.DeviceType == FILE_DEVICE_NETWORK_FILE_SYSTEM || (device.Characteristics & 0x10 /* FILE_REMOTE_DEVICE */))
        invalid("Remote volumes are unsupported.");
    regularHandle(directory.get(), true);
    for (const auto& component : path.parent_path().relative_path()) {
        directory = openRelative(directory.get(), component.native(), FILE_TRAVERSE | FILE_READ_ATTRIBUTES,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OPEN, FILE_DIRECTORY_FILE);
        if (!directory) invalid("Cannot access a local parent directory.");
        regularHandle(directory.get(), true);
    }
    return directory;
}

FileHandle openSource(const std::filesystem::path& path) {
    const auto parent = parentDirectory(path);
    auto file = openRelative(parent.get(), path.filename().native(), GENERIC_READ, FILE_SHARE_READ,
                             FILE_OPEN, FILE_NON_DIRECTORY_FILE | FILE_SEQUENTIAL_ONLY);
    if (!file) invalid("Cannot open the DOCX file for reading.");
    regularHandle(file.get(), false);
    return file;
}

size_t archiveSize(HANDLE file) {
    LARGE_INTEGER length{};
    if (GetFileType(file) != FILE_TYPE_DISK || !GetFileSizeEx(file, &length))
        invalid("The source must be a regular local file.");
    if (length.QuadPart < 22 || length.QuadPart > static_cast<LONGLONG>(maxArchive))
        invalid("The DOCX is empty, truncated, or exceeds the 64 MiB archive limit.");
    return static_cast<size_t>(length.QuadPart);
}

std::vector<unsigned char> readArchive(const std::filesystem::path& input, std::stop_token stop) {
    if (stop.stop_requested()) invalid("Document loading was cancelled.");
    auto file = openSource(localPath(input));
    std::vector<unsigned char> result(archiveSize(file.get()));
    for (size_t offset = 0; offset < result.size();) {
        if (stop.stop_requested()) invalid("Document loading was cancelled.");
        DWORD done = 0;
        const DWORD chunk = static_cast<DWORD>(std::min(MiB, result.size() - offset));
        if (!ReadFile(file.get(), result.data() + offset, chunk, &done, nullptr) || done != chunk)
            invalid("Could not read the entire DOCX file.");
        offset += done;
    }
    return result;
}

} // namespace

Directory canonicalDirectory(std::vector<unsigned char>& bytes) {
    if (bytes.size() < 22) invalid("The ZIP central directory is missing.");
    const auto floor = bytes.size() - std::min<size_t>(bytes.size(), 65535 + 22);
    for (size_t at = bytes.size() - 22;; --at) {
        if (little(bytes, at, 4) == 0x06054b50 && little(bytes, at + 20, 2) == bytes.size() - at - 22) {
            const auto count = little(bytes, at + 10, 2);
            const auto size = little(bytes, at + 12, 4);
            const auto offset = little(bytes, at + 16, 4);
            if (!count || count > 4096 || size > 4 * MiB || offset > at || size != at - offset ||
                little(bytes, at + 4, 4) || little(bytes, at + 8, 2) != count)
                invalid("Unsupported or invalid ZIP central directory (split or ZIP64 archives are unsupported).");
            if (at >= 20 && little(bytes, at - 20, 4) == 0x07064b50)
                invalid("ZIP64 central directory is unsupported.");
            size_t cursor = offset;
            for (unsigned i = 0; i < count; ++i) {
                if (at - cursor < 46 || little(bytes, cursor, 4) != 0x02014b50 || little(bytes, cursor + 34, 2))
                    invalid("Invalid ZIP central directory member.");
                const size_t record = 46 + little(bytes, cursor + 28, 2) + little(bytes, cursor + 30, 2) +
                                      little(bytes, cursor + 32, 2);
                if (record > at - cursor || little(bytes, cursor + 20, 4) == UINT32_MAX ||
                    little(bytes, cursor + 24, 4) == UINT32_MAX || little(bytes, cursor + 42, 4) == UINT32_MAX)
                    invalid("Unsupported ZIP central directory member.");
                cursor += record;
            }
            if (cursor != at) invalid("Unexpected data in ZIP central directory.");
            // Only expose the validated EOCD to miniz. ZIP comments are never document data.
            bytes.resize(at + 22);
            bytes[at + 20] = bytes[at + 21] = 0;
            return {offset, size, count};
        }
        if (at == floor) invalid("The ZIP central directory is missing.");
    }
}

namespace {
constexpr bool validMemberSizes(unsigned method, uint64_t compressed, uint64_t expanded) {
    return method != 0 || compressed == expanded;
}
static_assert(validMemberSizes(0, 9, 9) && !validMemberSizes(0, 9, 8) && !validMemberSizes(0, 8, 9));
static_assert(validMemberSizes(8, 9, 8));

size_t localEntryEnd(const std::vector<unsigned char>& bytes, size_t central,
                     const mz_zip_archive_file_stat& stat, std::string_view name) {
    constexpr size_t header = 30;
    if (central < header || stat.m_local_header_ofs > central - header)
        invalid("A ZIP member starts outside the archive data.");
    const auto at = static_cast<size_t>(stat.m_local_header_ofs);
    const auto nameSize = little(bytes, at + 26, 2);
    const auto extraSize = little(bytes, at + 28, 2);
    const auto flags = little(bytes, at + 6, 2);
    if (little(bytes, at, 4) != 0x04034b50 || nameSize != name.size() ||
        flags != stat.m_bit_flag || little(bytes, at + 8, 2) != stat.m_method ||
        nameSize + extraSize > central - at - header ||
        std::string_view(reinterpret_cast<const char*>(bytes.data() + at + header), nameSize) != name)
        invalid("The ZIP contains malformed local headers.");
    const auto data = at + header + nameSize + extraSize;
    if (stat.m_comp_size > central - data) invalid("A ZIP member crosses the central directory.");
    const auto end = data + static_cast<size_t>(stat.m_comp_size);
    if (flags & 8) {
        const auto valid = [&](size_t descriptor) {
            return central - descriptor >= 12 && little(bytes, descriptor, 4) == stat.m_crc32 &&
                   little(bytes, descriptor + 4, 4) == stat.m_comp_size &&
                   little(bytes, descriptor + 8, 4) == stat.m_uncomp_size;
        };
        if (central - end >= 16 && little(bytes, end, 4) == 0x08074b50 && valid(end + 4)) return end + 16;
        if (valid(end)) return end + 12;
        invalid("The ZIP contains a malformed data descriptor.");
    }
    if (little(bytes, at + 14, 4) != stat.m_crc32 || little(bytes, at + 18, 4) != stat.m_comp_size ||
        little(bytes, at + 22, 4) != stat.m_uncomp_size) invalid("The ZIP contains inconsistent member sizes or CRC.");
    return end;
}

Ns nsOf(std::wstring_view uri) {
    using enum Ns;
    if (uri.empty()) return Unqualified;
    if (uri == L"http://schemas.openxmlformats.org/wordprocessingml/2006/main" ||
        uri == L"http://purl.oclc.org/ooxml/wordprocessingml/main") return Word;
    if (uri == L"http://schemas.openxmlformats.org/officeDocument/2006/relationships" ||
        uri == L"http://purl.oclc.org/ooxml/officeDocument/relationships") return Rel;
    if (uri == L"http://schemas.openxmlformats.org/package/2006/relationships") return Package;
    if (uri == L"http://schemas.openxmlformats.org/package/2006/content-types") return Types;
    if (uri == L"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing" ||
        uri == L"http://purl.oclc.org/ooxml/drawingml/wordprocessingDrawing") return Drawing;
    if (uri == L"http://schemas.openxmlformats.org/drawingml/2006/main" ||
        uri == L"http://purl.oclc.org/ooxml/drawingml/main") return DrawingMain;
    if (uri == L"http://schemas.openxmlformats.org/drawingml/2006/picture" ||
        uri == L"http://purl.oclc.org/ooxml/drawingml/picture") return Picture;
    if (uri == L"http://www.w3.org/2000/xmlns/") return NamespaceDeclaration;
    if (uri == L"http://schemas.openxmlformats.org/officeDocument/2006/math" ||
        uri == L"http://purl.oclc.org/ooxml/officeDocument/math") return Math;
    if (uri == L"http://schemas.openxmlformats.org/drawingml/2006/chart" ||
        uri == L"http://purl.oclc.org/ooxml/drawingml/chart") return Chart;
    if (uri == L"http://schemas.microsoft.com/office/word/2010/wordprocessingShape") return WordShape;
    if (uri == L"http://schemas.microsoft.com/office/word/2010/wordprocessingGroup") return WordGroup;
    if (uri == L"urn:schemas-microsoft-com:vml") return Vml;
    if (uri == L"http://schemas.openxmlformats.org/markup-compatibility/2006") return Markup;
    if (uri == L"http://schemas.openxmlformats.org/package/2006/metadata/core-properties") return Core;
    if (uri == L"http://purl.org/dc/elements/1.1/") return Dublin;
    if (uri == L"http://purl.org/dc/terms/") return DublinTerms;
    return Other;
}

void checkXml(HRESULT hr) {
    if (FAILED(hr)) invalid("Invalid or unsupported XML in the DOCX. DTDs and entity declarations are prohibited.");
}

std::wstring_view localName(IXmlReader& reader) {
    const wchar_t* value = nullptr;
    UINT size = 0;
    checkXml(reader.GetLocalName(&value, &size));
    if (size > 1024) invalid("An XML name exceeds the size limit.");
    return {value, size};
}

Ns xmlNamespace(IXmlReader& reader) {
    const wchar_t* value = nullptr;
    UINT size = 0;
    checkXml(reader.GetNamespaceUri(&value, &size));
    return nsOf({value, size});
}

std::string xmlValue(IXmlReader& reader) {
    const wchar_t* value = nullptr;
    UINT size = 0;
    checkXml(reader.GetValue(&value, &size));
    if (size > maxOutput) invalid("An XML value exceeds the size limit.");
    if (!size) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, size, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0 || static_cast<size_t>(bytes) > maxOutput) invalid("An XML value exceeds the size limit.");
    std::string text(bytes, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, size, text.data(), bytes, nullptr, nullptr))
        invalid("Invalid Unicode text.");
    return text;
}

Node parseXml(const std::vector<unsigned char>& bytes, size_t& nodes, const Package& package) {
    std::unique_ptr<IStream, Release<IStream>> stream(SHCreateMemStream(bytes.data(), static_cast<UINT>(bytes.size())));
    if (!stream) invalid("Could not allocate an XML stream.");
    IXmlReader* raw = nullptr;
    checkXml(CreateXmlReader(__uuidof(IXmlReader), reinterpret_cast<void**>(&raw), nullptr));
    std::unique_ptr<IXmlReader, Release<IXmlReader>> reader(raw);
    checkXml(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit));
    checkXml(reader->SetProperty(XmlReaderProperty_MaxElementDepth, 64));
    checkXml(reader->SetInput(stream.get()));

    Node root;
    std::vector<Node*> stack{&root};
    XmlNodeType type{};
    HRESULT status;
    while ((status = reader->Read(&type)) == S_OK) {
        package.spend();
        if (type == XmlNodeType_Element) {
            if (++nodes > maxNodes) invalid("The DOCX has too many XML nodes.");
            Node& node = stack.back()->children.emplace_back();
            node.package = &package;
            node.ns = xmlNamespace(*reader);
            node.name = narrow(localName(*reader));
            const bool empty = reader->IsEmptyElement() != FALSE;
            UINT attributes = 0;
            checkXml(reader->GetAttributeCount(&attributes));
            if (attributes > 64 || nodes + attributes > maxNodes) invalid("The DOCX has too many XML attributes.");
            nodes += attributes;
            if (attributes) {
                checkXml(reader->MoveToFirstAttribute());
                for (UINT i = 0; i < attributes; ++i) {
                    node.attributes.push_back({xmlNamespace(*reader), narrow(localName(*reader)), xmlValue(*reader)});
                    if (i + 1 < attributes) checkXml(reader->MoveToNextAttribute());
                }
                checkXml(reader->MoveToElement());
            }
            if (node.is(Ns::Markup, "Choice")) {
                // Resolve each prefix at the point of use, including local rebinding.
                auto supported = [&](std::string_view prefix) {
                    auto lookup = [&](const Node& scope) -> std::optional<bool> {
                        for (const auto& a : scope.attributes) {
                            package.spend();
                            if (a.ns != Ns::NamespaceDeclaration || a.name != prefix) continue;
                            if (a.value.size() > 128) return false;
                            const auto ns = nsOf(widen(a.value));
                            return ns == Ns::Word || ns == Ns::Math || ns == Ns::Chart || ns == Ns::Drawing ||
                                   ns == Ns::DrawingMain || ns == Ns::Picture || ns == Ns::Vml ||
                                   ns == Ns::WordShape || ns == Ns::WordGroup;
                        }
                        return {};
                    };
                    if (auto result = lookup(node)) return *result;
                    for (auto s = stack.rbegin(); s != stack.rend(); ++s)
                        if (auto result = lookup(**s)) return *result;
                    return false;
                };
                auto names = node.attr("Requires", Ns::Unqualified);
                while (!names.empty()) {
                    const auto start = names.find_first_not_of(" \t\r\n");
                    if (start == names.npos) break;
                    names.remove_prefix(start);
                    const auto end = names.find_first_of(" \t\r\n");
                    node.supportedChoice = supported(names.substr(0, end));
                    if (!node.supportedChoice || end == names.npos) break;
                    names.remove_prefix(end);
                }
            }
            if (!empty) stack.push_back(&node);
        } else if (type == XmlNodeType_EndElement) {
            if (stack.size() <= 1) invalid("Invalid XML element nesting.");
            stack.pop_back();
        } else if ((type == XmlNodeType_Text || type == XmlNodeType_CDATA || type == XmlNodeType_Whitespace) &&
                   stack.size() > 1) {
            auto& node = *stack.back();
            if (type != XmlNodeType_Whitespace || node.word("t") || node.word("instrText") ||
                node.is(Ns::Math, "t") || node.is(Ns::DrawingMain, "t") ||
                node.ns == Ns::Core || node.ns == Ns::Dublin || node.ns == Ns::DublinTerms) {
                auto value = xmlValue(*reader);
                if (value.size() > maxOutput - node.text.size()) invalid("An XML value exceeds the size limit.");
                if (node.text.empty()) node.text = std::move(value);
                else node.text += value;
            }
        }
    }
    checkXml(status);
    if (root.children.size() != 1 || stack.size() != 1) invalid("An XML part has no valid root element.");
    return std::move(root.children.front());
}

std::string_view relationName(std::string_view uri) {
    constexpr std::array prefixes{
        std::string_view("http://schemas.openxmlformats.org/officeDocument/2006/relationships/"),
        std::string_view("http://purl.oclc.org/ooxml/officeDocument/relationships/"),
        std::string_view("http://schemas.openxmlformats.org/package/2006/relationships/metadata/")
    };
    for (auto prefix : prefixes) if (uri.starts_with(prefix)) return uri.substr(prefix.size());
    return {};
}

int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string decode(std::string_view segment) {
    std::string result;
    for (size_t i = 0; i < segment.size(); ++i) {
        if (segment[i] != '%') { result += segment[i]; continue; }
        if (i + 2 >= segment.size() || hex(segment[i + 1]) < 0 || hex(segment[i + 2]) < 0) return {};
        result += static_cast<char>(16 * hex(segment[i + 1]) + hex(segment[i + 2]));
        i += 2;
    }
    return result;
}

}

std::wstring widen(std::string_view value) {
    if (value.empty()) return {};
    if (value.size() > INT_MAX) invalid("UTF-8 string exceeds the supported size.");
    const auto count = static_cast<int>(value.size());
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), count, nullptr, 0);
    if (!size) invalid("Invalid UTF-8 text.");
    std::wstring result(size, L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), count, result.data(), size))
        invalid("Invalid UTF-8 text.");
    return result;
}

std::string narrow(std::wstring_view value) {
    if (value.empty()) return {};
    if (value.size() > INT_MAX) invalid("Unicode string exceeds the supported size.");
    const auto count = static_cast<int>(value.size());
    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), count, nullptr, 0, nullptr, nullptr);
    if (!size) invalid("Invalid Unicode text.");
    std::string result(size, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), count, result.data(), size, nullptr, nullptr))
        invalid("Invalid Unicode text.");
    return result;
}

std::filesystem::path localPath(const std::filesystem::path& input) {
    auto path = std::filesystem::absolute(input).lexically_normal();
    path.make_preferred();
    auto name = path.native();
    if (name.size() < 4 || name.size() > 32000 || name[1] != L':' || name[2] != L'\\' ||
        !((name[0] >= L'A' && name[0] <= L'Z') || (name[0] >= L'a' && name[0] <= L'z')) ||
        name.find_first_of(L":*?\"<>|/", 2) != std::wstring::npos ||
        std::any_of(name.begin(), name.end(), [](wchar_t c) { return c < 32; }))
        invalid("Choose a regular file on a local drive.");
    const auto drive = GetDriveTypeW(name.substr(0, 3).c_str());
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_RAMDISK && drive != DRIVE_CDROM)
        invalid("Remote and device paths are not supported.");
    for (const auto& component : path.relative_path()) {
        const auto& part = component.native();
        if (part.empty() || part.back() == L'.' || part.back() == L' ') invalid("Invalid file name.");
    }
    return path;
}

std::shared_ptr<void> guardSource(const std::filesystem::path& input) {
    return std::shared_ptr<void>(openSource(localPath(input)));
}

void checkArchiveSize(const std::shared_ptr<void>& source) { archiveSize(source.get()); }

void exportNew(const std::filesystem::path& input, const std::string& contents, bool markdown) {
    const auto path = localPath(input);
    if (lowerAscii(narrow(path.extension().native())) != (markdown ? ".md" : ".txt"))
        invalid("Choose a file name with the correct export extension (.txt or .md).");
    if (contents.size() > maxOutput) invalid("Export exceeds the output limit.");
    auto parent = parentDirectory(path);
    GUID guid{};
    wchar_t unique[40]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, unique, 40)) invalid("Cannot name the export.");
    const auto temp = std::wstring(L".DocxReader-") + unique + L".tmp";
    const auto leaf = path.filename().native();
    const auto bytes = static_cast<ULONG>(leaf.size() * sizeof(wchar_t));
    const auto size = static_cast<ULONG>(offsetof(FILE_RENAME_INFORMATION, FileName) + bytes);
    std::vector<unsigned char> storage(std::max<size_t>(size, sizeof(FILE_RENAME_INFORMATION)));
    auto* rename = reinterpret_cast<FILE_RENAME_INFORMATION*>(storage.data());
    rename->RootDirectory = parent.get();
    rename->FileNameLength = bytes;
    std::copy(leaf.begin(), leaf.end(), rename->FileName);
    auto file = openRelative(parent.get(), temp, GENERIC_WRITE | DELETE, 0, FILE_CREATE,
                             FILE_NON_DIRECTORY_FILE | FILE_DELETE_ON_CLOSE);
    if (!file) invalid("Cannot create the export file.");
    DWORD written = 0;
    IO_STATUS_BLOCK io{};
    if (!WriteFile(file.get(), contents.data(), static_cast<DWORD>(contents.size()), &written, nullptr) ||
        written != contents.size() || !FlushFileBuffers(file.get()))
        invalid("Could not write the export file.");
    if (NtSetInformationFile(file.get(), &io, rename, size, FileRenameInformation) < 0)
        invalid("Cannot publish the export file. Choose a new file name.");
    // Disarm create-time cleanup only after the final name belongs to this handle.
    FILE_DISPOSITION_INFO_EX keep{FILE_DISPOSITION_FLAG_ON_CLOSE};
    if (!SetFileInformationByHandle(file.get(), FileDispositionInfoEx, &keep, sizeof(keep)))
        invalid("The destination filesystem could not commit the export.");
}

const Node* Node::child(Ns space, std::string_view local) const {
    for (size_t i = 0; i < children.size(); ++i) {
        if (i % 32 == 0) package->spend();
        if (children[i].is(space, local)) return &children[i];
    }
    return nullptr;
}

std::string_view Node::attr(std::string_view local, Ns space) const {
    if (!attributes.empty()) package->spend(1 + attributes.size() / 8);
    for (const auto& item : attributes) if (item.ns == space && item.name == local) return item.value;
    return {};
}

Package::Package(const std::filesystem::path& path, std::stop_token stop) : bytes_(readArchive(path, stop)), stop_(stop) {
    checkStop();
    const auto central = canonicalDirectory(bytes_);
    if (!mz_zip_reader_init_mem(&zip_, bytes_.data(), bytes_.size(), MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY)) invalid("Invalid ZIP archive.");
    try {
        uint64_t declared = 0;
        const auto count = mz_zip_reader_get_num_files(&zip_);
        if (mz_zip_is_zip64(&zip_) || count != central.count || zip_.m_central_directory_file_ofs != central.offset ||
            mz_zip_get_central_dir_size(&zip_) != central.size) invalid("Inconsistent ZIP central directory.");
        std::vector<std::pair<size_t, size_t>> ranges;
        ranges.reserve(count);
        for (mz_uint i = 0; i < count; ++i) {
            spend();
            mz_zip_archive_file_stat stat{};
            std::array<char, 1025> name{};
            const auto length = mz_zip_reader_get_filename(&zip_, i, name.data(), static_cast<mz_uint>(name.size()));
            if (!length || length > name.size() || !mz_zip_reader_file_stat(&zip_, i, &stat))
                invalid("Malformed ZIP entry.");
            const std::string_view filename(name.data(), length - 1);
            spend(1 + filename.size() / 32);
            if (!safeEntry(filename) || !entries_.emplace(lowerAscii(filename), i).second)
                invalid("The ZIP contains an unsafe or duplicate entry name.");
            if (!stat.m_is_supported || stat.m_is_encrypted || stat.m_uncomp_size > 128 * MiB ||
                (declared += stat.m_uncomp_size) > 512 * MiB)
                invalid("The ZIP contains unsupported entries or exceeds the expansion limit.");
            if (!validMemberSizes(stat.m_method, stat.m_comp_size, stat.m_uncomp_size))
                invalid("Invalid stored member size.");
            const auto end = localEntryEnd(bytes_, central.offset, stat, filename);
            ranges.emplace_back(static_cast<size_t>(stat.m_local_header_ofs), end);
            if (!mz_zip_validate_file(&zip_, i, MZ_ZIP_FLAG_VALIDATE_HEADERS_ONLY))
                invalid("The ZIP contains malformed entry headers.");
        }
        std::sort(ranges.begin(), ranges.end());
        for (size_t i = 1; i < ranges.size(); ++i)
            if (ranges[i].first < ranges[i - 1].second) invalid("The ZIP contains overlapping entries.");
    } catch (...) {
        mz_zip_reader_end(&zip_);
        throw;
    }
}

Package::~Package() { mz_zip_reader_end(&zip_); }

std::vector<unsigned char> Package::partBytes(const std::string& part) {
    checkStop();
    const auto found = entries_.find(lowerAscii(part));
    mz_zip_archive_file_stat stat{};
    if (found == entries_.end() || !mz_zip_reader_file_stat(&zip_, found->second, &stat) || stat.m_is_directory)
        invalid("A required OOXML part is missing.");
    const auto size = stat.m_uncomp_size;
    if (!size || size > maxPart || size > maxXml - xmlBytes_) invalid("The DOCX exceeds its XML expansion limit.");
    xmlBytes_ += static_cast<size_t>(size);
    spend(1 + (size + stat.m_comp_size) / 32);
    std::vector<unsigned char> bytes(static_cast<size_t>(size));
    if (!mz_zip_reader_extract_to_mem(&zip_, found->second, bytes.data(), bytes.size(), 0))
        invalid("Corrupted compressed data or CRC mismatch in an OOXML part.");
    return bytes;
}

Node Package::xml(const std::string& part) {
    return parseXml(partBytes(part), xmlNodes_, *this);
}

Relations Package::relations(const std::string& part) {
    const auto slash = part.rfind('/');
    auto name = slash == std::string::npos ? std::string("_rels/") + part :
        part.substr(0, slash + 1) + "_rels/" + part.substr(slash + 1);
    name += ".rels";
    if (!entries_.contains(lowerAscii(name))) return {};
    const auto root = xml(name);
    if (!root.is(Ns::Package, "Relationships")) invalid("Invalid OOXML relationships part.");
    Relations result;
    for (const auto& node : root.children) {
        if (!node.is(Ns::Package, "Relationship")) continue;
        const auto id = node.attr("Id", Ns::Unqualified);
        const auto target = node.attr("Target", Ns::Unqualified);
        const auto mode = node.attr("TargetMode", Ns::Unqualified);
        if (id.empty() || id.size() > 256 || target.empty() || target.size() > 8192 ||
            (!mode.empty() && mode != "Internal" && mode != "External") ||
            !result.emplace(id, Relationship{std::string(relationName(node.attr("Type", Ns::Unqualified))),
                                             std::string(target), mode == "External"}).second)
            invalid("Malformed or duplicate OOXML relationship.");
    }
    return result;
}

std::string Package::internal(const std::string& source, const Relationship& rel) const {
    if (rel.external) return {};
    spend(1 + (source.size() + rel.target.size()) / 32);
    std::string_view target = rel.target;
    std::string raw;
    std::string decoded;
    if (target.starts_with('/')) {
        target.remove_prefix(1);
    } else if (auto slash = source.rfind('/'); slash != std::string::npos) {
        raw.assign(source, 0, slash + 1);
        decoded = raw;
    }
    while (!target.empty()) {
        const auto slash = target.find('/');
        const auto segment = target.substr(0, slash);
        if (segment == "..") {
            if (raw.empty() || decoded.empty()) invalid("An OOXML relationship escapes the archive.");
            auto parent = [](std::string& value) {
                const auto previous = value.rfind('/', value.size() > 1 ? value.size() - 2 : 0);
                value.resize(previous == std::string::npos ? 0 : previous + 1);
            };
            parent(raw);
            parent(decoded);
        } else if (segment != ".") {
            const auto unescaped = decode(segment);
            if (!safeSegment(segment) || !safeSegment(unescaped)) invalid("Unsafe OOXML part path.");
            raw.append(segment);
            decoded += unescaped;
            if (slash != std::string_view::npos) { raw += '/'; decoded += '/'; }
        }
        if (slash == std::string_view::npos) break;
        target.remove_prefix(slash + 1);
    }
    if (raw.empty() || raw.ends_with('/') || raw.size() > 1024) invalid("Invalid OOXML part path.");
    if (entries_.contains(lowerAscii(raw))) return raw;
    if (entries_.contains(lowerAscii(decoded))) return decoded;
    return raw;
}

std::string Package::mainPart() {
    const auto rootRelations = relations("");
    const auto main = relatedPart(*this, "", rootRelations, "officeDocument");
    if (main.empty()) invalid("The package does not contain a Word document.");
    const auto types = xml("[Content_Types].xml");
    if (!types.is(Ns::Types, "Types")) invalid("Invalid OOXML content types.");
    for (const auto& node : types.children) {
        spend();
        const bool specific = node.is(Ns::Types, "Override");
        if (!specific && !node.is(Ns::Types, "Default")) continue;
        const auto key = node.attr(specific ? "PartName" : "Extension", Ns::Unqualified);
        const auto value = node.attr("ContentType", Ns::Unqualified);
        if (key.size() > 1025 || value.size() > 1024) invalid("Oversized content type declaration.");
        spend(1 + (key.size() + value.size()) / 32);
        if (specific) overrideTypes_.try_emplace(lowerAscii(key), value);
        else defaultTypes_.insert_or_assign(lowerAscii(key), std::string(value));
    }
    constexpr std::string_view expected = "application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml";
    if (contentType(main) != expected) invalid("Unsupported Word document type.");
    return main;
}

std::string Package::contentType(const std::string& part) const {
    const auto path = lowerAscii(part);
    const auto dot = path.rfind('.');
    spend(1 + path.size() / 32);
    if (const auto it = overrideTypes_.find("/" + path); it != overrideTypes_.end()) return it->second;
    if (dot == std::string::npos) return {};
    const auto it = defaultTypes_.find(path.substr(dot + 1));
    return it == defaultTypes_.end() ? std::string{} : it->second;
}

const Relationship* relation(const Relations& relations, std::string_view id, std::string_view type) {
    if (id.size() > 256) invalid("A relationship identifier exceeds its size limit.");
    const auto found = relations.find(std::string(id));
    if (found == relations.end() || found->second.type != type) return nullptr;
    return &found->second;
}

std::string relatedPart(Package& pkg, const std::string& source, const Relations& relations, std::string_view type) {
    std::string result;
    for (const auto& [id, item] : relations) {
        pkg.spend();
        if (item.type != type || item.external) continue;
        if (!result.empty()) invalid("Duplicate OOXML relationship for a unique part.");
        result = pkg.internal(source, item);
    }
    return result;
}

// Import a deliberately small, inert subset of HTML. Unsupported HTML gets a
// labelled placeholder at the anchor instead of a partial, misleading excerpt.
std::optional<std::string> Package::htmlText(const std::string& part) {
    const auto bytes = partBytes(part);
    std::unique_ptr<IStream, Release<IStream>> stream(SHCreateMemStream(bytes.data(), static_cast<UINT>(bytes.size())));
    if (!stream) invalid("Cannot allocate an embedded document stream.");
    IXmlReader* raw = nullptr;
    checkXml(CreateXmlReader(__uuidof(IXmlReader), reinterpret_cast<void**>(&raw), nullptr));
    std::unique_ptr<IXmlReader, Release<IXmlReader>> reader(raw);
    checkXml(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit));
    checkXml(reader->SetProperty(XmlReaderProperty_MaxElementDepth, 64));
    checkXml(reader->SetInput(stream.get()));
    std::string out;
    bool pendingSpace = false;
    unsigned breaks = 0;
    auto append = [&](std::string_view value) {
        if (value.size() > maxOutput - out.size()) invalid("Embedded text exceeds the output limit.");
        out.append(value);
    };
    XmlNodeType type{};
    HRESULT status;
    while ((status = reader->Read(&type)) == S_OK) {
        spend();
        if (type == XmlNodeType_Element || type == XmlNodeType_EndElement) {
            const auto name = lowerAscii(narrow(localName(*reader)));
            if (type == XmlNodeType_Element) {
                UINT attributes{};
                checkXml(reader->GetAttributeCount(&attributes));
                // Attributes can change visibility, supply alt text or a target.
                // Only namespace declarations and language are irrelevant here.
                if (attributes) {
                    checkXml(reader->MoveToFirstAttribute());
                    for (UINT i = 0; i < attributes; ++i) {
                        spend();
                        if (xmlNamespace(*reader) != Ns::NamespaceDeclaration && localName(*reader) != L"lang")
                            return {};
                        if (i + 1 < attributes) checkXml(reader->MoveToNextAttribute());
                    }
                    checkXml(reader->MoveToElement());
                }
            }
            if (name == "br") {
                if (type == XmlNodeType_Element) { append("\n"); pendingSpace = false; }
            } else if (name == "p" || name == "div" ||
                       (name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6')) {
                if (!out.empty()) breaks = 2;
            } else if (name != "html" && name != "body" && name != "span" &&
                       name != "b" && name != "i" && name != "strong" && name != "em" && name != "u") return {};
        } else if (type == XmlNodeType_Text || type == XmlNodeType_CDATA || type == XmlNodeType_Whitespace) {
            const auto text = xmlValue(*reader);
            spend(1 + text.size() / 32);
            for (const char c : text) {
                if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { pendingSpace = true; continue; }
                if (breaks) append("\n\n");
                else if (pendingSpace && !out.empty() && out.back() != '\n') append(" ");
                breaks = 0;
                pendingSpace = false;
                append(std::string_view(&c, 1));
            }
        }
    }
    if (FAILED(status)) return {};
    return out;
}

}

