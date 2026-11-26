#include <windows.h>
#include <shobjidl.h>
#include <shellapi.h>
#include "PluginInterface.h"
#include "menuCmdID.h"
#include "document.h"
#include "preview_edit.h"
#include "resource.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <exception>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>
#include <unordered_set>
#include <optional>
#include <unordered_map>

namespace {

constexpr wchar_t name[] = L"DocxReader";
constexpr wchar_t workerWindowClass[] = L"DocxReader.Worker.1";
constexpr UINT_PTR workerTimer = 1;
constexpr UINT applyPending = WM_APP + 1;
constexpr UINT convertOpened = WM_APP + 2;
constexpr UINT workerDone = WM_APP + 3;
constexpr size_t maxTabs = 32;
constexpr size_t maxCached = 48 * 1024 * 1024;
constexpr LPARAM utf8NoBom = 4;
constexpr LPARAM unixEol = 2;

NppData npp;
HINSTANCE module = nullptr;
bool closing = false;
bool ready = false;
HWND settingsWindow = nullptr;

struct Setting {
    int control;
    const wchar_t* key;
    bool docx::Options::*field;
};

constexpr std::array settings{
    Setting{IDC_IMAGES, L"ShowImages", &docx::Options::images},
    Setting{IDC_ALT, L"ShowImageAlt", &docx::Options::imageAlt},
    Setting{IDC_HEADINGS, L"MarkdownHeadings", &docx::Options::markdownHeadings},
    Setting{IDC_TABLES, L"PreserveTables", &docx::Options::tables},
    Setting{IDC_HEADERS, L"IncludeHeadersAndFooters", &docx::Options::headers},
    Setting{IDC_FOOTNOTES, L"IncludeFootnotes", &docx::Options::footnotes},
    Setting{IDC_METADATA, L"IncludeMetadata", &docx::Options::metadata},
    Setting{IDC_COMMENTS, L"IncludeComments", &docx::Options::comments},
    Setting{IDC_HIDDEN, L"ShowHiddenText", &docx::Options::hiddenText}
};

LRESULT call(UINT message, WPARAM wparam = 0, LPARAM lparam = 0) {
    return SendMessageW(npp._nppHandle, message, wparam, lparam);
}

void message(const wchar_t* text, UINT type = MB_ICONINFORMATION) {
    MessageBoxW(npp._nppHandle, text, name, MB_OK | type);
}

void showError() noexcept {
    try {
        throw;
    } catch (const std::exception& error) {
        try { message(docx::widen(error.what()).c_str(), MB_ICONERROR); }
        catch (...) { message(L"Could not complete the operation.", MB_ICONERROR); }
    } catch (...) {
        message(L"Could not complete the operation.", MB_ICONERROR);
    }
}

void require(bool condition, const char* text) {
    if (!condition) throw std::runtime_error(text);
}

using Buffer = UINT_PTR;

Buffer activeBuffer() { return static_cast<Buffer>(call(NPPM_GETCURRENTBUFFERID)); }

std::filesystem::path bufferPath(Buffer id) {
    const auto length = call(NPPM_GETFULLPATHFROMBUFFERID, id);
    if (length <= 0 || length > 32767) return {};
    std::wstring path(length + 1, L'\0');
    if (call(NPPM_GETFULLPATHFROMBUFFERID, id, reinterpret_cast<LPARAM>(path.data())) != length) return {};
    path.resize(length);
    return path;
}

HWND editor() {
    int view = -1;
    call(NPPM_GETCURRENTSCINTILLA, 0, reinterpret_cast<LPARAM>(&view));
    if (view == 0) return npp._scintillaMainHandle;
    if (view == 1) return npp._scintillaSecondHandle;
    return nullptr;
}

bool equalOrdinal(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

struct CoCleanup {
    ~CoCleanup() { CoUninitialize(); }
};

struct Release {
    void operator()(IFileDialog* value) const { value->Release(); }
    void operator()(IShellItem* value) const { value->Release(); }
};

struct FreeText {
    void operator()(wchar_t* value) const { CoTaskMemFree(value); }
};

std::filesystem::path chooseFile(bool save, bool markdown = false,
                                 const std::filesystem::path& source = {}) {
    require(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "The Windows file dialog is unavailable.");
    CoCleanup co;
    IFileDialog* raw = nullptr;
    const auto& clsid = save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog;
    require(SUCCEEDED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&raw))),
            "Could not create the Windows file dialog.");
    std::unique_ptr<IFileDialog, Release> dialog(raw);
    const COMDLG_FILTERSPEC type = !save ? COMDLG_FILTERSPEC{L"Word document (*.docx)", L"*.docx"} :
        markdown ? COMDLG_FILTERSPEC{L"Markdown (*.md)", L"*.md"} : COMDLG_FILTERSPEC{L"Text (*.txt)", L"*.txt"};
    FILEOPENDIALOGOPTIONS flags{};
    require(SUCCEEDED(dialog->GetOptions(&flags)), "Could not read file dialog options.");
    flags |= FOS_FORCEFILESYSTEM | FOS_DONTADDTORECENT | FOS_NODEREFERENCELINKS | FOS_PATHMUSTEXIST |
             FOS_NOCHANGEDIR;
    if (save) flags = (flags | FOS_STRICTFILETYPES) & ~FOS_OVERWRITEPROMPT;
    else flags |= FOS_FILEMUSTEXIST;
    require(SUCCEEDED(dialog->SetOptions(flags)) && SUCCEEDED(dialog->SetFileTypes(1, &type)),
            "Could not configure the Windows file dialog.");
    dialog->SetTitle(save ? (markdown ? L"Export as Markdown" : L"Export as TXT") : L"Open DOCX");
    if (save) {
        dialog->SetDefaultExtension(markdown ? L"md" : L"txt");
        const auto suggested = source.stem().wstring() + (markdown ? L".md" : L".txt");
        dialog->SetFileName(suggested.c_str());
        const auto parent = source.parent_path();
        IShellItem* folder = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(parent.c_str(), nullptr, IID_PPV_ARGS(&folder)))) {
            std::unique_ptr<IShellItem, Release> location(folder);
            dialog->SetFolder(location.get());
        }
    }
    const auto result = dialog->Show(npp._nppHandle);
    if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return {};
    require(SUCCEEDED(result), "The Windows file dialog failed.");
    IShellItem* selected = nullptr;
    require(SUCCEEDED(dialog->GetResult(&selected)), "No file was selected.");
    std::unique_ptr<IShellItem, Release> item(selected);
    wchar_t* path = nullptr;
    require(SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)), "The selection has no file path.");
    std::unique_ptr<wchar_t, FreeText> text(path);
    return std::filesystem::path(text.get());
}

std::filesystem::path configFile() {
    const auto length = call(NPPM_GETPLUGINSCONFIGDIR);
    if (length <= 0 || length > 32000) return {};
    std::wstring path(static_cast<size_t>(length + 1), L'\0');
    if (call(NPPM_GETPLUGINSCONFIGDIR, path.size(), reinterpret_cast<LPARAM>(path.data())) == 0) return {};
    path.resize(static_cast<size_t>(length));
    return std::filesystem::path(path) / L"DocxReader.ini";
}

INT_PTR CALLBACK settingsProc(HWND dialog, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_INITDIALOG) {
        settingsWindow = dialog;
        SetWindowLongPtrW(dialog, DWLP_USER, lparam);
        auto& options = *reinterpret_cast<docx::Options*>(lparam);
        for (const auto& setting : settings)
            CheckDlgButton(dialog, setting.control, options.*setting.field ? BST_CHECKED : BST_UNCHECKED);
        EnableWindow(GetDlgItem(dialog, IDC_ALT), options.images);
        call(NPPM_DARKMODESUBCLASSANDTHEME, NppDarkMode::dmfInit, reinterpret_cast<LPARAM>(dialog));
        return TRUE;
    }
    if (msg == WM_COMMAND) {
        const auto id = LOWORD(wparam);
        if (id == IDC_IMAGES) {
            EnableWindow(GetDlgItem(dialog, IDC_ALT), IsDlgButtonChecked(dialog, IDC_IMAGES) == BST_CHECKED);
            return TRUE;
        }
        if (id == IDOK || id == IDCANCEL) {
            if (id == IDOK) {
                auto& options = *reinterpret_cast<docx::Options*>(GetWindowLongPtrW(dialog, DWLP_USER));
                for (const auto& setting : settings)
                    options.*setting.field = IsDlgButtonChecked(dialog, setting.control) == BST_CHECKED;
            }
            EndDialog(dialog, id);
            return TRUE;
        }
    }
    if (msg == WM_DESTROY) settingsWindow = nullptr;
    return FALSE;
}

struct Preview {
    std::filesystem::path source;
    std::shared_ptr<void> sourceLock;
    docx::Document document;
    std::optional<docx::Document> pending;
    HWND writer = nullptr;
    bool applying = false;
    PreviewState editState = PreviewState::fresh;
    ~Preview() { if (writer) DestroyWindow(writer); }
};

struct Request {
    std::filesystem::path source;
    docx::Options options;
    Buffer target = 0;
};

struct Work {
    Request request;
    docx::Document document;
    std::exception_ptr error;
    std::atomic_bool finished{false};
    std::jthread thread;
};

class State;
std::shared_ptr<State> state;

class State {
public:
    State() : configuration(configFile()) {
        if (!configuration.empty()) {
            for (const auto& setting : settings) {
                options.*setting.field = GetPrivateProfileIntW(L"Preview", setting.key, options.*setting.field,
                                                               configuration.c_str()) != 0;
            }
        }
    }

    ~State() {
        if (running) running->thread.request_stop();
        running.reset();
        tabs.clear();
        if (window) DestroyWindow(window);
        if (windowClass) UnregisterClassW(workerWindowClass, module);
    }

    Buffer open(std::filesystem::path path, std::shared_ptr<void> lock = {}) {
        require(equalOrdinal(path.extension().native(), L".docx"), "Choose a file with the .docx extension.");
        path = std::filesystem::absolute(path).lexically_normal();
        path.make_preferred();
        for (const auto& [buffer, preview] : tabs) {
            if (equalOrdinal(preview->source.native(), path.native())) {
                const Buffer id = buffer;
                activate(id);
                return id;
            }
        }
        require(tabs.size() < maxTabs, "Close a DocxReader preview before opening another document.");
        if (!lock) lock = docx::guardSource(path);
        docx::checkArchiveSize(lock);
        ensureWindow();
        const auto id = createPreview(path, std::move(lock));
        try { enqueue({std::move(path), options, id}); }
        catch (...) { closeFresh(id); throw; }
        return id;
    }

    void reload() {
        const auto buffer = activeBuffer();
        const auto found = tabs.find(buffer);
        require(found != tabs.end(), "Select a DocxReader preview to reload.");
        if ((running && running->request.target == buffer) ||
            std::any_of(queue.begin(), queue.end(), [&](const Request& item) { return item.target == buffer; })) return;
        enqueue({found->second->source, options, buffer});
    }

    void save(bool markdown) {
        const auto buffer = activeBuffer();
        const auto selected = tabs.find(buffer);
        require(selected != tabs.end(), "Select a DocxReader preview to export.");
        const auto source = selected->second->source;
        auto path = chooseFile(true, markdown, source);
        if (path.empty()) return;
        const auto tab = tabs.find(buffer);
        require(tab != tabs.end(), "The selected preview was closed.");
        require(tab->second->editState == PreviewState::ready, "Reload the preview before exporting it.");
        const auto& document = tab->second->document;
        docx::exportNew(path, markdown ? document.markdown : document.text, markdown);
    }

    void configure() {
        auto next = options;
        const auto result = DialogBoxParamW(module, MAKEINTRESOURCEW(IDD_SETTINGS), npp._nppHandle,
                                           settingsProc, reinterpret_cast<LPARAM>(&next));
        require(result != -1, "Could not open the DocxReader Settings dialog.");
        if (result != IDOK) return;
        require(!configuration.empty(), "The Notepad++ plugin configuration directory is unavailable.");
        std::error_code error;
        std::filesystem::create_directories(configuration.parent_path(), error);
        require(!error, "Could not create the plugin configuration directory.");
        std::wstring values;
        for (const auto& setting : settings) {
            values += setting.key;
            values += next.*setting.field ? L"=1" : L"=0";
            values += L'\0';
        }
        values += L'\0';
        require(WritePrivateProfileSectionW(L"Preview", values.c_str(), configuration.c_str()),
                "Could not save DocxReader settings.");
        options = next;
    }

    void closed(Buffer buffer, bool saved) {
        if (saved) {
            const auto it = native.find(buffer);
            if (it != native.end() && !equalOrdinal(it->second.path.native(), bufferPath(buffer).native()))
                native.erase(it);
        } else if (call(NPPM_GETPOSFROMBUFFERID, buffer, MAIN_VIEW) < 0) {
            if (spare == buffer) spare = 0;
            native.erase(buffer);
            std::erase(opened, buffer);
        }
        if (!tabs.contains(buffer)) return;
        if (saved) {
            // Untitled buffers have a display name. A successful Save As binds an absolute path.
            if (!bufferPath(buffer).is_absolute()) return;
        } else if (call(NPPM_GETPOSFROMBUFFERID, buffer, MAIN_VIEW) >= 0) return;
        if (!tabs.erase(buffer)) return;
        std::erase_if(queue, [&](const Request& item) { return item.target == buffer; });
        if (running && running->request.target == buffer) {
            running->request.target = 0;
            running->thread.request_stop();
        }
    }

    void activated() {
        const auto id = activeBuffer();
        protect(id);
        if (window && (spare || tabs.contains(id) || native.contains(id)))
            PostMessageW(window, applyPending, 0, 0);
    }

    void protect(Buffer id, bool hostCleared = false) {
        if (restoringReadOnly || !id) return;
        HWND pinned = nullptr;
        std::shared_ptr<Preview> tab;
        const auto it = tabs.find(id);
        if (it != tabs.end()) {
            tab = it->second;
            if (tab->applying) return; // replacePreview locks the document after its transaction.
            pinned = tab->writer;
        } else {
            if (!native.contains(id) || activeBuffer() != id) return;
            const auto path = bufferPath(id);
            const auto raw = native.find(id);
            if (raw == native.end() || !equalOrdinal(raw->second.path.native(), path.native())) return;
            pinned = editor();
        }
        if (!pinned) return;
        restoringReadOnly = true;
        struct Reset { bool& flag; ~Reset() { flag = false; } } reset{restoringReadOnly};
        // The host command always acts on the active view. Never use it for a
        // background notification, or for an ID the host has already recycled.
        if (hostCleared && activeBuffer() == id &&
            SendMessageW(editor(), SCI_GETDOCPOINTER, 0, 0) == SendMessageW(pinned, SCI_GETDOCPOINTER, 0, 0))
            call(NPPM_MENUCOMMAND, 0, IDM_EDIT_TOGGLEREADONLY);
        if ((tab || (activeBuffer() == id && editor() == pinned)) && !SendMessageW(pinned, SCI_GETREADONLY, 0, 0))
            SendMessageW(pinned, SCI_SETREADONLY, TRUE, 0);
    }

    void remember(Buffer id, const std::filesystem::path& path, bool snapshot = false) {
        if (auto it = native.find(id); it != native.end()) {
            it->second.snapshot |= snapshot;
            return;
        }
        ensureWindow();
        Native entry{path, {}, snapshot};
        // Even a malformed local ZIP can be held against writes and replacement.
        try { entry.lock = docx::guardSource(path); } catch (const std::exception&) {}
        native.emplace(id, std::move(entry));
        opened.push_back(id);
        if (activeBuffer() == id && !SendMessageW(editor(), SCI_GETREADONLY, 0, 0))
            call(NPPM_MENUCOMMAND, 0, IDM_EDIT_TOGGLEREADONLY);
        schedule();
    }

    void schedule() {
        if (ready && !closing && !draining && !posted && !opened.empty()) {
            posted = PostMessageW(window, convertOpened, 0, 0) != FALSE;
            require(posted, "Cannot schedule the DOCX preview.");
        }
    }

    // The host otherwise silently recycles a lone clean untitled buffer when loading any file.
    void beforeOpen() {
        const Buffer original = activeBuffer();
        if (tabs.contains(original) && call(NPPM_GETNBOPENFILES, 0,
            call(NPPM_GETCURRENTVIEW) == MAIN_VIEW ? PRIMARY_VIEW : SECOND_VIEW) == 1) {
            call(NPPM_MENUCOMMAND, 0, IDM_FILE_NEW);
            const auto id = activeBuffer();
            if (id && id != original && !tabs.contains(id) && !bufferPath(id).is_absolute() &&
                !SendMessageW(editor(), SCI_GETLENGTH, 0, 0) && !SendMessageW(editor(), SCI_GETMODIFY, 0, 0)) {
                spare = id;
                spareName = bufferPath(id);
            }
        }
    }

    static void moveLeft(Buffer id, int view, LRESULT index) {
        auto pos = call(NPPM_GETPOSFROMBUFFERID, id, view);
        while (pos >= 0 && (pos >> 30) == view && (pos & 0x3fffffff) > index && activeBuffer() == id) {
            call(NPPM_MENUCOMMAND, 0, IDM_VIEW_TAB_MOVEBACKWARD);
            const auto next = call(NPPM_GETPOSFROMBUFFERID, id, view);
            if (next != pos - 1) break;
            pos = next;
        }
    }

    void restoreSessionPaths() {
        if (tabs.empty()) return;
        int argc = 0;
        auto args = CommandLineToArgvW(GetCommandLineW(), &argc);
        bool noSession = false;
        for (int i = 1; args && i < argc; ++i) noSession |= equalOrdinal(args[i], L"-nosession");
        if (args) LocalFree(args);
        if (noSession) return;
        // Let the host apply its own session preferences. Use only verified, locked local paths.
        // No plugin session file or plaintext backup is needed.
        const Buffer selected = activeBuffer();
        const int selectedView = static_cast<int>(call(NPPM_GETCURRENTVIEW));
        Buffer restore = selected;
        for (int view : {MAIN_VIEW, SUB_VIEW}) {
            std::vector<Buffer> ids;
            const auto count = call(NPPM_GETNBOPENFILES, 0, view == MAIN_VIEW ? PRIMARY_VIEW : SECOND_VIEW);
            for (LRESULT i = 0; i < count; ++i) {
                const Buffer id = call(NPPM_GETBUFFERIDFROMPOS, i, view);
                ids.push_back(id);
            }
            LRESULT index = 0;
            for (const Buffer id : ids) {
                const auto pos = call(NPPM_GETPOSFROMBUFFERID, id, view);
                if (pos < 0 || (pos >> 30) != view) continue;
                const bool isPreview = tabs.contains(id);
                if (!isPreview && bufferPath(id).is_absolute() && (pos & 0x3fffffff) == index) {
                    ++index;
                    continue;
                }
                // The hidden secondary view has a single default empty buffer.
                if (!isPreview && ids.size() == 1 && !bufferPath(id).is_absolute() &&
                    view != selectedView) continue;
                call(NPPM_ACTIVATEDOC, view, pos & 0x3fffffff);
                if (activeBuffer() != id) continue;
                const auto it = tabs.find(id);
                if (it == tabs.end()) {
                    // Empty untitled tabs are omitted from session.xml while the host records a physical index.
                    if (!bufferPath(id).is_absolute() && !SendMessageW(editor(), SCI_GETLENGTH, 0, 0)) continue;
                    moveLeft(id, view, index++);
                    continue;
                }
                auto preview = it->second;
                if (SendMessageW(editor(), SCI_GETMODIFY, 0, 0)) continue;
                try {
                    auto checkPath = docx::guardSource(preview->source);
                    docx::checkArchiveSize(checkPath);
                    if (!call(NPPM_DOOPEN, 0, reinterpret_cast<LPARAM>(preview->source.c_str()))) continue;
                } catch (const std::exception&) { continue; }
                const Buffer source = activeBuffer();
                if (!equalOrdinal(bufferPath(source).native(), preview->source.native())) continue;
                if (call(NPPM_GETCURRENTVIEW) != view) {
                    call(NPPM_MENUCOMMAND, 0, IDM_VIEW_CLONE_TO_ANOTHER_VIEW);
                    if (activeBuffer() != source || call(NPPM_GETCURRENTVIEW) != view) continue;
                }
                remember(source, preview->source);
                moveLeft(source, view, index++);
                if (id == selected) restore = source;
                const auto remaining = call(NPPM_GETPOSFROMBUFFERID, id, view);
                if (remaining >= 0 && (remaining >> 30) == view) {
                    call(NPPM_ACTIVATEDOC, view, remaining & 0x3fffffff);
                    if (activeBuffer() == id) call(NPPM_MENUCOMMAND, 0, IDM_FILE_CLOSE);
                }
            }
        }
        activate(restore, selectedView);
    }

private:
    struct Native {
        std::filesystem::path path;
        std::shared_ptr<void> lock;
        bool snapshot;
    };
    std::unordered_map<Buffer, Native> native;
    std::deque<Buffer> opened;
    bool draining = false;
    bool posted = false;
    bool restoringReadOnly = false;
    Buffer spare = 0;
    std::filesystem::path spareName;

    void releaseSpare() {
        const auto selected = activeBuffer();
        if (!spare || selected == spare) return;
        const auto id = spare;
        spare = 0;
        const int view = static_cast<int>(call(NPPM_GETCURRENTVIEW));
        activate(id);
        if (activeBuffer() == id && bufferPath(id) == spareName &&
            !SendMessageW(editor(), SCI_GETMODIFY, 0, 0) && !SendMessageW(editor(), SCI_GETLENGTH, 0, 0))
            call(NPPM_MENUCOMMAND, 0, IDM_FILE_CLOSE);
        activate(selected, view);
    }

    void convert(Buffer id, Native source) {
        const auto selected = activeBuffer();
        const int view = static_cast<int>(call(NPPM_GETCURRENTVIEW));
        // Recheck the ID and path after every activation. IDs can be reused after close.
        auto matches = [&] { return activeBuffer() == id &&
            equalOrdinal(bufferPath(id).native(), source.path.native()); };
        if (call(NPPM_GETPOSFROMBUFFERID, id, view) < 0) return;
        activate(id);
        if (!matches()) return;
        if (!SendMessageW(editor(), SCI_GETREADONLY, 0, 0))
            call(NPPM_MENUCOMMAND, 0, IDM_EDIT_TOGGLEREADONLY);
        if (!matches()) return;
        if (source.snapshot || SendMessageW(editor(), SCI_GETMODIFY, 0, 0)) {
            message(L"This DOCX has recovered or unsaved changes. Its buffer was preserved for recovery.", MB_ICONWARNING);
            if (selected != id) activate(selected, view);
            return;
        }
        const int originalView = static_cast<int>(call(NPPM_GETCURRENTVIEW));
        const int other = originalView == MAIN_VIEW ? SUB_VIEW : MAIN_VIEW;
        const auto position = call(NPPM_GETPOSFROMBUFFERID, id, originalView);
        const auto otherPosition = call(NPPM_GETPOSFROMBUFFERID, id, other);
        const bool cloned = otherPosition >= 0 && (otherPosition >> 30) == other;
        std::exception_ptr error;
        Buffer preview = 0;
        try {
            preview = open(source.path, source.lock);
            if (activeBuffer() == preview && call(NPPM_GETCURRENTVIEW) == originalView)
                moveLeft(preview, originalView, position & 0x3fffffff);
            if (cloned && (call(NPPM_GETPOSFROMBUFFERID, preview, other) >> 30) != other) {
                call(NPPM_MENUCOMMAND, 0, IDM_VIEW_CLONE_TO_ANOTHER_VIEW);
                if (activeBuffer() == preview && call(NPPM_GETCURRENTVIEW) == other)
                    moveLeft(preview, other, otherPosition & 0x3fffffff);
            }
        } catch (...) { error = std::current_exception(); }
        for (int target : {originalView, other}) {
            const auto pos = call(NPPM_GETPOSFROMBUFFERID, id, target);
            if (pos < 0 || (pos >> 30) != target) continue;
            activate(id, target);
            if (!matches() || SendMessageW(editor(), SCI_GETMODIFY, 0, 0)) break;
            call(NPPM_MENUCOMMAND, 0, IDM_FILE_CLOSE);
        }
        if (selected != id) activate(selected, view);
        else if (preview) activate(preview, originalView);
        require(call(NPPM_GETPOSFROMBUFFERID, id, view) < 0, "Could not close the original DOCX tab safely.");
        if (error) std::rethrow_exception(error);
    }

    void drain() {
        posted = false;
        if (draining || closing || !ready) return;
        draining = true;
        struct Reset { bool& flag; ~Reset() { flag = false; } } reset{draining};
        while (!closing && !opened.empty()) {
            const auto id = opened.front();
            opened.pop_front();
            const auto it = native.find(id);
            if (it != native.end()) {
                try { convert(id, it->second); } catch (...) { showError(); }
            }
        }
    }
    static LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
        if (msg == WM_NCCREATE) {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto self = state;
        if (self.get() != reinterpret_cast<State*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA))) self.reset();
        try {
            if (self && msg == convertOpened) {
                self->drain();
                return 0;
            }
            if (self && !closing && (msg == workerDone || (msg == WM_TIMER && wparam == workerTimer))) {
                self->finish();
                return 0;
            }
            if (self && !closing && msg == applyPending) {
                self->releaseSpare();
                self->apply();
                self->protect(activeBuffer());
                return 0;
            }
        } catch (...) {
            showError();
        }
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    void ensureWindow() {
        if (window) return;
        if (!windowClass) {
            const WNDCLASSW wc{0, dispatch, 0, 0, module, nullptr, nullptr, nullptr, nullptr, workerWindowClass};
            windowClass = RegisterClassW(&wc);
            require(windowClass, "Could not create the DocxReader worker class.");
        }
        if (!window)
            window = CreateWindowExW(0, workerWindowClass, name, 0, 0, 0, 0, 0, HWND_MESSAGE,
                                     nullptr, module, this);
        require(window != nullptr, "Could not create the DocxReader worker window.");
    }

    void enqueue(Request request) {
        queue.push_back(std::move(request));
        start();
    }

    void start() {
        if (running || closing || queue.empty()) return;
        auto work = std::make_unique<Work>();
        work->request = std::move(queue.front());
        queue.pop_front();
        // Wake immediately on completion. The timer also covers a full Windows message queue.
        require(SetTimer(window, workerTimer, 1000, nullptr) != 0, "Could not schedule the DOCX worker.");
        try {
            work->thread = std::jthread([task = work.get(), target = window](std::stop_token stop) {
                try { task->document = docx::read(task->request.source, task->request.options, stop); }
                catch (...) { task->error = std::current_exception(); }
                task->finished.store(true, std::memory_order_release);
                PostMessageW(target, workerDone, 0, 0);
            });
        } catch (...) {
            KillTimer(window, workerTimer);
            throw;
        }
        running = std::move(work);
    }

    void finish() {
        if (!running || !running->finished.load(std::memory_order_acquire)) return;
        KillTimer(window, workerTimer);
        auto completed = std::move(running);
        completed->thread.join();
        try {
            const auto buffer = completed->request.target;
            if (buffer && tabs.contains(buffer)) {
                if (completed->error) std::rethrow_exception(completed->error);
                accept(buffer, std::move(completed->document));
            }
        } catch (...) {
            closeFresh(completed->request.target);
            showError();
        }
        start();
    }

    static size_t size(const docx::Document& value) {
        return value.preview.size() + value.markdown.size() + value.text.size();
    }

    void accept(Buffer target, docx::Document document) {
        size_t cached = size(document);
        for (const auto& [id, tab] : tabs) {
            cached += size(tab->document);
            if (id != target && tab->pending) cached += size(*tab->pending);
        }
        require(cached <= maxCached, "Close some DocxReader previews to make room for this document.");
        auto tab = tabs.at(target);
        tab->pending.emplace(std::move(document));
        if (activeBuffer() == target) apply(target, tab);
    }

    void closeFresh(Buffer id) {
        const auto it = tabs.find(id);
        if (it == tabs.end() || it->second->editState != PreviewState::fresh) return;
        const auto tab = it->second;
        const auto selected = activeBuffer();
        const int selectedView = static_cast<int>(call(NPPM_GETCURRENTVIEW));
        for (int view : {MAIN_VIEW, SUB_VIEW}) {
            const auto pos = call(NPPM_GETPOSFROMBUFFERID, id, view);
            if (pos < 0 || (pos >> 30) != view) continue;
            activate(id, view);
            const auto path = bufferPath(id);
            if (activeBuffer() != id || path.empty() || path.has_root_path() ||
                SendMessageW(editor(), SCI_GETDOCPOINTER, 0, 0) != SendMessageW(tab->writer, SCI_GETDOCPOINTER, 0, 0) ||
                SendMessageW(editor(), SCI_GETLENGTH, 0, 0) || SendMessageW(editor(), SCI_GETMODIFY, 0, 0)) break;
            call(NPPM_MENUCOMMAND, 0, IDM_FILE_CLOSE);
        }
        if (selected != id) activate(selected, selectedView);
    }

    Buffer createPreview(const std::filesystem::path& source, std::shared_ptr<void> lock) {
        std::unordered_set<Buffer> existing;
        for (int view : {MAIN_VIEW, SUB_VIEW}) {
            const auto count = call(NPPM_GETNBOPENFILES, 0, view == MAIN_VIEW ? PRIMARY_VIEW : SECOND_VIEW);
            for (LRESULT i = 0; i < count; ++i) existing.insert(call(NPPM_GETBUFFERIDFROMPOS, i, view));
        }
        call(NPPM_MENUCOMMAND, 0, IDM_FILE_NEW);
        const auto buffer = activeBuffer();
        require(buffer && !existing.contains(buffer), "Notepad++ did not select a new preview tab.");
        const auto sci = editor();
        require(sci && !SendMessageW(sci, SCI_GETLENGTH, 0, 0) && !SendMessageW(sci, SCI_GETMODIFY, 0, 0),
                "The new preview must be empty.");
        const auto doc = SendMessageW(sci, SCI_GETDOCPOINTER, 0, 0);
        // On setup failure only discard the pristine, unbound document created by this call.
        struct NewTab {
            Buffer id;
            HWND view;
            LRESULT document;
            bool committed = false;
            ~NewTab() {
                if (committed || closing || activeBuffer() != id || editor() != view ||
                    SendMessageW(view, SCI_GETDOCPOINTER, 0, 0) != document ||
                    SendMessageW(view, SCI_GETLENGTH, 0, 0) || SendMessageW(view, SCI_GETMODIFY, 0, 0)) return;
                try {
                    auto path = bufferPath(id);
                    if (!path.empty() && !path.has_root_path()) call(NPPM_MENUCOMMAND, 0, IDM_FILE_CLOSE);
                } catch (...) {}
            }
        } newTab{buffer, sci, doc};
        auto tab = std::make_shared<Preview>();
        tab->source = source;
        tab->sourceLock = std::move(lock);
        tab->writer = CreateWindowExW(0, L"Scintilla", nullptr, WS_CHILD, 0, 0, 0, 0, window, nullptr,
                                      reinterpret_cast<HINSTANCE>(GetClassLongPtrW(sci, GCLP_HMODULE)), nullptr);
        require(tab->writer && buffer == activeBuffer(), "Cannot pin the preview editor.");
        SendMessageW(tab->writer, SCI_SETDOCPOINTER, 0, doc);
        require(doc && SendMessageW(tab->writer, SCI_GETDOCPOINTER, 0, 0) == doc, "Cannot pin the preview document.");
        const auto fresh = [&] {
            return !closing && activeBuffer() == buffer && editor() == sci &&
                   SendMessageW(sci, SCI_GETDOCPOINTER, 0, 0) == doc &&
                   !SendMessageW(sci, SCI_GETLENGTH, 0, 0) && !SendMessageW(sci, SCI_GETMODIFY, 0, 0);
        };
        require(fresh() && call(NPPM_SETBUFFERENCODING, buffer, utf8NoBom) &&
                fresh() && call(NPPM_SETBUFFERLANGTYPE, buffer, L_TEXT) &&
                fresh() && call(NPPM_SETBUFFERFORMAT, buffer, unixEol),
                "Notepad++ could not configure the new preview.");
        const auto base = tab->source.filename().wstring();
        bool named = false;
        for (unsigned number = 1; !named && number <= maxTabs + 1; ++number) {
            require(fresh(), "The new preview tab changed.");
            const std::wstring suffix = number == 1 ? L"" : L" [" + std::to_wstring(number) + L"]";
            auto title = base + suffix;
            named = call(NPPM_SETUNTITLEDNAME, buffer, reinterpret_cast<LPARAM>(title.c_str()));
            if (!named && base.size() > 110 && fresh()) {
                auto prefix = base.substr(0, 96);
                if (prefix.back() >= 0xd800 && prefix.back() <= 0xdbff) prefix.pop_back();
                const auto shorter = prefix + L"….docx" + suffix;
                named = call(NPPM_SETUNTITLEDNAME, buffer, reinterpret_cast<LPARAM>(shorter.c_str()));
            }
        }
        require(named && fresh(),
                "The preview tab changed while it was being created.");
        if (!SendMessageW(sci, SCI_GETREADONLY, 0, 0)) call(NPPM_MENUCOMMAND, 0, IDM_EDIT_TOGGLEREADONLY);
        require(fresh() && SendMessageW(sci, SCI_GETREADONLY, 0, 0),
                "The preview tab changed before its first write.");
        require(tabs.emplace(buffer, tab).second, "The new tab is already in use.");
        newTab.committed = true;
        return buffer;
    }

    static void activate(Buffer buffer, int preferred = -1) {
        if (preferred < 0) preferred = static_cast<int>(call(NPPM_GETCURRENTVIEW));
        const auto position = call(NPPM_GETPOSFROMBUFFERID, buffer, preferred);
        if (position >= 0 && (activeBuffer() != buffer || call(NPPM_GETCURRENTVIEW) != (position >> 30)))
            call(NPPM_ACTIVATEDOC, position >> 30, position & 0x3fffffff);
    }

    void apply() {
        const auto buffer = activeBuffer();
        const auto found = tabs.find(buffer);
        if (found != tabs.end()) apply(buffer, found->second);
    }

    void apply(Buffer buffer, std::shared_ptr<Preview> tab) {
        if (!tab->pending || tab->applying) return;
        tab->applying = true;
        struct Reset { bool& flag; ~Reset() { flag = false; } } reset{tab->applying};
        const auto sci = editor();
        auto send = [writer = tab->writer](UINT msg, WPARAM wp = 0, LPARAM lp = 0) {
            return SendMessageW(writer, msg, wp, lp);
        };
        const auto doc = send(SCI_GETDOCPOINTER);
        const bool firstWrite = tab->editState == PreviewState::fresh;
        const auto current = [&] {
            return !closing && activeBuffer() == buffer && sci && SendMessageW(sci, SCI_GETDOCPOINTER, 0, 0) == doc;
        };
        if (!current()) {
            require(!firstWrite, "The new preview tab changed.");
            return;
        }
        auto next = std::move(*tab->pending);
        tab->pending.reset();
        const auto previousLine = SendMessageW(sci, SCI_GETFIRSTVISIBLELINE, 0, 0);
        const auto displayName = bufferPath(buffer);
        require(!displayName.empty() && !displayName.has_root_path(), "The preview is no longer an untitled document.");
        if (!firstWrite && !send(SCI_GETREADONLY)) call(NPPM_MENUCOMMAND, 0, IDM_EDIT_TOGGLEREADONLY);
        // The private view holds a reference to the host document even if its tab is closed.
        const auto result = replacePreview(send, next.preview, tab->editState);
        if (result == PreviewEdit::inconsistent) tab->editState = PreviewState::inconsistent;
        require(tab->editState != PreviewState::inconsistent || result == PreviewEdit::applied,
                "Notepad++ could not restore the preview. Reload it before exporting.");
        require(result == PreviewEdit::applied, "Notepad++ could not display the new preview.");
        tab->editState = PreviewState::ready;
        std::string().swap(next.preview);
        tab->document = std::move(next);
        if (current()) SendMessageW(sci, SCI_GOTOPOS, 0, 0);
        if (previousLine > 0 && current()) SendMessageW(sci, SCI_SETFIRSTVISIBLELINE, previousLine, 0);
    }

    std::filesystem::path configuration;
    docx::Options options;
    std::unordered_map<Buffer, std::shared_ptr<Preview>> tabs;
    std::deque<Request> queue;
    std::unique_ptr<Work> running;
    HWND window = nullptr;
    ATOM windowClass = 0;
};

std::shared_ptr<State> instance() {
    require(!closing, "Notepad++ is closing.");
    if (!state) state = std::make_shared<State>();
    return state;
}

template<class Action> void command(Action operation) noexcept {
    if (closing) return;
    try { operation(); }
    catch (...) { showError(); }
}

void openDocx() { command([] {
    auto path = chooseFile(false);
    if (!path.empty()) instance()->open(std::move(path));
}); }
void reload() { command([] { instance()->reload(); }); }
void exportTxt() { command([] { instance()->save(false); }); }
void exportMd() { command([] { instance()->save(true); }); }
void configure() { command([] { instance()->configure(); }); }
void about() {
    message(L"DocxReader 1.1.1 (x64)\nOffline DOCX text previews for Notepad++\n"
            L"Settings apply to newly opened or reloaded documents.\n"
            L"Assign an open shortcut in Settings > Shortcut Mapper > Plugin commands.");
}

FuncItem commands[] = {
    {L"Open DOCX…", openDocx},
    {L"Reload Document", reload},
    {L"Export as TXT…", exportTxt},
    {L"Export as Markdown…", exportMd},
    {L"Settings…", configure},
    {L"About", about}
};

void arguments(const wchar_t* raw) {
    if (!raw) return;
    std::wstring_view args(raw);
    constexpr std::wstring_view key = L"DocxReader_Open=";
    while (!args.empty()) {
        const auto separator = args.find(';');
        const auto argument = args.substr(0, separator);
        if (argument.starts_with(key) && argument.size() > key.size())
            instance()->open(std::filesystem::path(argument.substr(key.size())));
        if (separator == std::wstring_view::npos) break;
        args.remove_prefix(separator + 1);
    }
}

void detect(Buffer id, bool snapshot = false) {
    const auto path = bufferPath(id);
    if (path.is_absolute() && equalOrdinal(path.extension().native(), L".docx"))
        instance()->remember(id, path, snapshot);
}

void scanOpenFiles() {
    for (int view : {MAIN_VIEW, SUB_VIEW}) {
        const auto count = call(NPPM_GETNBOPENFILES, 0, view == MAIN_VIEW ? PRIMARY_VIEW : SECOND_VIEW);
        for (LRESULT i = 0; i < count; ++i)
            detect(call(NPPM_GETBUFFERIDFROMPOS, i, view));
    }
    if (state) state->schedule();
}

}

BOOL WINAPI DllMain(HINSTANCE dll, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) module = dll;
    return TRUE;
}

void setInfo(NppData data) { npp = data; }
const wchar_t* getName() { return name; }
BOOL isUnicode() { return TRUE; }
LRESULT messageProc(UINT, WPARAM, LPARAM) { return TRUE; }

FuncItem* getFuncsArray(int* count) {
    if (count) *count = static_cast<int>(std::size(commands));
    return commands;
}

void beNotified(SCNotification* notification) {
    if (!notification) return;
    const auto& hdr = notification->nmhdr;
    if (hdr.code == NPPN_FILEBEFOREOPEN && state) {
        try { state->beforeOpen(); } catch (...) {}
    }
    if (hdr.code == NPPN_FILEOPENED || hdr.code == NPPN_SNAPSHOTDIRTYFILELOADED)
        command([&] { detect(hdr.idFrom, hdr.code == NPPN_SNAPSHOTDIRTYFILELOADED); });
    if (hdr.code == NPPN_READY || hdr.code == NPPN_CANCELSHUTDOWN) {
        closing = false;
        ready = true;
        command(scanOpenFiles);
        if (state) command([] { auto keep = state; keep->activated(); });
    }
    if (hdr.code == NPPN_BEFORESHUTDOWN) {
        closing = true;
        try { if (state) state->restoreSessionPaths(); } catch (...) {}
    }
    if (hdr.code == NPPN_SHUTDOWN) {
        closing = true;
        state.reset();
        return;
    }
    if (hdr.code == NPPN_CMDLINEPLUGINMSG)
        command([&] { arguments(reinterpret_cast<const wchar_t*>(hdr.idFrom)); });
    if (!state) return;
    if (hdr.code == NPPN_READONLYCHANGED && !(hdr.idFrom & DOCSTATUS_READONLY) && !closing)
        command([&] { auto keep = state; keep->protect(reinterpret_cast<Buffer>(hdr.hwndFrom), true); });
    if (hdr.code == NPPN_FILECLOSED || hdr.code == NPPN_FILESAVED) {
        try { auto keep = state; keep->closed(hdr.idFrom, hdr.code == NPPN_FILESAVED); }
        catch (...) { if (!closing) showError(); }
    }
    if (hdr.code == NPPN_BUFFERACTIVATED && !closing)
        command([] { auto keep = state; keep->activated(); });
    if (hdr.code == NPPN_DARKMODECHANGED && settingsWindow)
        call(NPPM_DARKMODESUBCLASSANDTHEME, NppDarkMode::dmfHandleChange,
             reinterpret_cast<LPARAM>(settingsWindow));
}
