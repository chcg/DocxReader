#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <shlobj.h>
#include "PluginInterface.h"
#include "menuCmdID.h"
#include "../src/preview_edit.h"

#include <array>
#include <vector>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

void check(bool condition, const char* explanation) {
    if (!condition) throw std::runtime_error(explanation);
}

LRESULT send(HWND window, UINT message, WPARAM param = 0, LPARAM value = 0) {
    DWORD_PTR result = 0;
    check(SendMessageTimeoutW(window, message, param, value, SMTO_ABORTIFHUNG | SMTO_BLOCK, 2000, &result),
          "Notepad++ did not process a window message.");
    return static_cast<LRESULT>(result);
}

std::wstring title(HWND window) {
    std::array<wchar_t, 1024> text{};
    return {text.data(), static_cast<size_t>(GetWindowTextW(window, text.data(), text.size()))};
}

DWORD monitoredPid = 0;
size_t networkSamples = 0;

void checkNetworkTables() {
    if (!monitoredPid) return;
    for (ULONG family : {AF_INET, AF_INET6}) {
        for (bool tcp : {true, false}) {
            DWORD size = 0;
            auto query = [&](void* data) {
                return tcp ? GetExtendedTcpTable(data, &size, FALSE, family, TCP_TABLE_OWNER_PID_ALL, 0)
                           : GetExtendedUdpTable(data, &size, FALSE, family, UDP_TABLE_OWNER_PID, 0);
            };
            if (query(nullptr) != ERROR_INSUFFICIENT_BUFFER) throw std::runtime_error("Endpoint table unavailable.");
            std::vector<unsigned char> table(size);
            DWORD status = query(table.data());
            if (status == ERROR_INSUFFICIENT_BUFFER) continue;
            check(status == NO_ERROR, "Endpoint monitoring failed.");
            auto inspect = [&](const auto* rows) {
                for (DWORD i = 0; i < rows->dwNumEntries; ++i)
                    check(rows->table[i].dwOwningPid != monitoredPid, "Network endpoint observed in isolated host.");
            };
            if (tcp && family == AF_INET) inspect(reinterpret_cast<MIB_TCPTABLE_OWNER_PID*>(table.data()));
            else if (tcp) inspect(reinterpret_cast<MIB_TCP6TABLE_OWNER_PID*>(table.data()));
            else if (family == AF_INET) inspect(reinterpret_cast<MIB_UDPTABLE_OWNER_PID*>(table.data()));
            else inspect(reinterpret_cast<MIB_UDP6TABLE_OWNER_PID*>(table.data()));
        }
    }
    ++networkSamples;
}

template<class Predicate> void wait(Predicate done, const char* reason) {
    const auto deadline = GetTickCount64() + 12000;
    do {
        checkNetworkTables();
        if (done()) return;
        Sleep(30);
    } while (GetTickCount64() < deadline);
    throw std::runtime_error(reason);
}

struct WindowSearch {
    DWORD pid;
    std::wstring_view needle;
    HWND result = nullptr;
};

BOOL CALLBACK findTop(HWND wnd, LPARAM lparam) {
    auto& search = *reinterpret_cast<WindowSearch*>(lparam);
    DWORD pid = 0;
    GetWindowThreadProcessId(wnd, &pid);
    if (pid != search.pid || !IsWindowVisible(wnd) || title(wnd).find(search.needle) == std::wstring::npos) return TRUE;
    search.result = wnd;
    return FALSE;
}

HWND topWindow(DWORD pid, std::wstring_view caption) {
    WindowSearch search{pid, caption};
    EnumWindows(findTop, reinterpret_cast<LPARAM>(&search));
    return search.result;
}

BOOL CALLBACK findEditor(HWND wnd, LPARAM lparam) {
    std::array<wchar_t, 64> type{};
    GetClassNameW(wnd, type.data(), type.size());
    if (!IsWindowVisible(wnd) || std::wstring_view(type.data()) != L"Scintilla") return TRUE;
    *reinterpret_cast<HWND*>(lparam) = wnd;
    return FALSE;
}

HWND editor(HWND window) {
    HWND result = nullptr;
    EnumChildWindows(window, findEditor, reinterpret_cast<LPARAM>(&result));
    check(result != nullptr, "No visible Scintilla editor in the isolated Notepad++ window.");
    return result;
}

std::string contents(HWND view) {
    const auto length = send(view, SCI_GETLENGTH);
    check(length >= 0 && length < 5000, "Unexpected editor size in the integration fixture.");
    std::string bytes;
    for (LRESULT i = 0; i < length; ++i)
        bytes += static_cast<char>(send(view, SCI_GETCHARAT, static_cast<WPARAM>(i)));
    return bytes;
}

UINT menuItem(HMENU menu, std::wstring_view name) {
    for (int i = 0; i < GetMenuItemCount(menu); ++i) {
        std::array<wchar_t, 256> item{};
        GetMenuStringW(menu, i, item.data(), item.size(), MF_BYPOSITION);
        if (std::wstring_view(item.data()).starts_with(name)) {
            const auto command = GetMenuItemID(menu, i);
            if (command != static_cast<UINT>(-1)) return command;
        }
        if (const auto nested = GetSubMenu(menu, i)) {
            if (const auto command = menuItem(nested, name)) return command;
        }
    }
    return 0;
}

HMENU findMenu(HMENU menu, std::wstring_view name) {
    for (int i = 0; i < GetMenuItemCount(menu); ++i) {
        const auto nested = GetSubMenu(menu, i);
        if (!nested) continue;
        std::array<wchar_t, 256> item{};
        GetMenuStringW(menu, i, item.data(), item.size(), MF_BYPOSITION);
        if (std::wstring_view(item.data()) == name) return nested;
        if (const auto match = findMenu(nested, name)) return match;
    }
    return nullptr;
}

void postCommand(HWND window, UINT id) {
    check(id != 0 && PostMessageW(window, WM_COMMAND, id, 0), "Could not invoke a Notepad++ command.");
}

struct EditSearch {
    HWND result = nullptr;
};

BOOL CALLBACK findFileName(HWND wnd, LPARAM lparam) {
    std::array<wchar_t, 32> type{};
    GetClassNameW(wnd, type.data(), type.size());
    if (std::wstring_view(type.data()) != L"Edit" || !IsWindowVisible(wnd)) return TRUE;
    auto& search = *reinterpret_cast<EditSearch*>(lparam);
    const auto id = GetDlgCtrlID(wnd);
    if (!search.result || id == 1001 || id == 0x480) search.result = wnd;
    return id != 1001 && id != 0x480;
}

void choose(HWND window, DWORD process, UINT command, std::wstring_view caption, const std::filesystem::path& file) {
    if (command) postCommand(window, command);
    HWND dialog = nullptr;
    HWND input = nullptr;
    wait([&] {
        dialog = topWindow(process, caption);
        if (!dialog) return false;
        EditSearch search;
        EnumChildWindows(dialog, findFileName, reinterpret_cast<LPARAM>(&search));
        input = search.result;
        return input != nullptr;
    }, "Could not find the file-name control in the native Windows dialog.");
    send(input, EM_SETSEL, 0, -1);
    for (const wchar_t character : file.native()) send(input, WM_CHAR, character, 1);
    std::array<wchar_t, 1024> entered{};
    send(input, WM_GETTEXT, entered.size(), reinterpret_cast<LPARAM>(entered.data()));
    check(std::wstring_view(entered.data()) == file.native(), "The Windows dialog did not keep the entered file name.");
    const auto button = GetDlgItem(dialog, IDOK);
    check(button && PostMessageW(button, BM_CLICK, 0, 0),
          "Could not confirm the native file dialog.");
    wait([&] { return !IsWindow(dialog); }, "The file dialog did not accept the file name.");
}

void controlOpen(HWND window, DWORD process, const std::filesystem::path& file) {
    const auto uiThread = GetWindowThreadProcessId(window, nullptr);
    wait([&] {
        GUITHREADINFO gui{};
        gui.cbSize = sizeof(gui);
        return IsWindowEnabled(window) && GetGUIThreadInfo(uiThread, &gui) &&
               !(gui.flags & (GUI_INMENUMODE | GUI_INMOVESIZE)) &&
               (!gui.hwndActive || gui.hwndActive == window);
    }, "The previous modal interaction did not return to the host.");
    check(AttachThreadInput(GetCurrentThreadId(), uiThread, TRUE), "Could not attach the private keyboard queue.");
    struct Restore {
        DWORD thread;
        BYTE keys[256]{};
        bool captured = false;
        ~Restore() {
            if (captured) SetKeyboardState(keys);
            AttachThreadInput(GetCurrentThreadId(), thread, FALSE);
        }
    } restore{uiThread};
    check(GetKeyboardState(restore.keys), "Could not read the private keyboard state.");
    restore.captured = true;
    BYTE keys[256]{};
    keys[VK_CONTROL] = keys[VK_LCONTROL] = 0x80;
    const auto focus = editor(window);
    SetActiveWindow(window);
    SetFocus(focus);
    check(GetFocus() == focus, "Ctrl+O has no focused editor in the private input queue.");
    const LPARAM scan = 1 | (MapVirtualKeyW('O', MAPVK_VK_TO_VSC) << 16);
    check(SetKeyboardState(keys) && PostMessageW(focus, WM_KEYDOWN, 'O', scan), "Could not deliver Ctrl+O.");
    wait([&] { return topWindow(process, L"Open") != nullptr; },
         "Focused Ctrl+O did not open a host dialog before the plugin received a file.");
    PostMessageW(focus, WM_KEYUP, 'O', scan | (3LL << 30));
    SetKeyboardState(restore.keys);
    choose(window, process, 0, L"Open", file);
}

void dropFile(HWND window, const std::filesystem::path& file) {
    const size_t bytes = (file.native().size() + 1) * sizeof(wchar_t);
    auto block = GlobalAlloc(GHND, sizeof(DROPFILES) + bytes + sizeof(wchar_t));
    check(block != nullptr, "Cannot allocate the shell drop.");
    auto drop = static_cast<DROPFILES*>(GlobalLock(block));
    drop->pFiles = sizeof(DROPFILES);
    drop->fWide = TRUE;
    memcpy(drop + 1, file.c_str(), bytes);
    GlobalUnlock(block);
    // WM_DROPFILES is marshalled by Windows. The receiving shell handler calls DragFinish.
    check(PostMessageW(window, WM_DROPFILES, reinterpret_cast<WPARAM>(block), 0), "Cannot post the shell drop.");
}

std::string readFile(const std::filesystem::path& path) {
    std::ifstream file;
    wait([&] {
        file.clear();
        file.open(path, std::ios::binary);
        return file.is_open();
    }, "The export file was not closed after writing.");
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void testPreviewTransaction() {
    for (int changed : {0, 1, 2}) {
        bool touched = false;
        auto changedTab = [&](UINT msg, WPARAM = 0, LPARAM = 0) -> LRESULT {
            if (msg == SCI_GETLENGTH) return changed == 0 ? 7 : 0;
            if (msg == SCI_GETMODIFY) return changed == 1;
            if (msg == SCI_GETREADONLY) return changed != 2;
            touched = true;
            return 0;
        };
        check(replacePreview(changedTab, "new", PreviewState::fresh) == PreviewEdit::changed && !touched,
              "First write modified a tab that changed during setup.");
    }
    for (int failure : {0, 1, 2, 3}) {
        std::string pinned = "previous";
        bool readOnly = true;
        bool savePoint = false;
        auto sendPinned = [&](UINT msg, WPARAM wp = 0, LPARAM lp = 0) -> LRESULT {
            if (msg == SCI_SETREADONLY) readOnly = wp != 0;
            if (msg == SCI_SETSAVEPOINT) savePoint = true;
            if (msg == SCI_GETLENGTH) return pinned.size();
            if (msg == SCI_GETSTATUS) return failure == 1 ? SC_STATUS_BADALLOC : SC_STATUS_OK;
            if (msg == SCI_APPENDTEXT) {
                if (failure != 1) pinned.append(reinterpret_cast<const char*>(lp), wp);
            }
            if (msg == SCI_DELETERANGE && failure != 3 && !(failure == 2 && wp == 0)) pinned.erase(wp, lp);
            return 0;
        };
        const auto result = replacePreview(sendPinned, "updated text");
        const auto expected = failure == 3 ? PreviewEdit::inconsistent :
                              failure == 0 ? PreviewEdit::applied : PreviewEdit::restored;
        check(readOnly && result == expected && savePoint == (failure != 3) &&
              pinned == (failure == 3 ? "previousupdated text" : failure == 0 ? "updated text" : "previous"),
              "Preview transaction did not preserve the old content on failure.");
        if (failure == 3) {
            failure = 1;
            check(replacePreview(sendPinned, "retry", PreviewState::inconsistent) == PreviewEdit::restored &&
                  !savePoint, "Failed retry marked an inconsistent preview clean.");
        }
    }
}

void verifySaveProtection(HWND window, DWORD pid, UINT command, const std::filesystem::path& source) {
    postCommand(window, command);
    HWND dialog = nullptr;
    wait([&] {
        EnumThreadWindows(GetWindowThreadProcessId(window, nullptr), [](HWND hwnd, LPARAM data) -> BOOL {
            wchar_t kind[32]{};
            GetClassNameW(hwnd, kind, 32);
            if (IsWindowVisible(hwnd) && std::wstring_view(kind) == L"#32770") {
                *reinterpret_cast<HWND*>(data) = hwnd;
                return FALSE;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&dialog));
        return dialog && GetDlgItem(dialog, IDCANCEL);
    }, "Native save dialog did not open.");
    DWORD owner = 0;
    GetWindowThreadProcessId(dialog, &owner);
    check(owner == pid, "Wrong dialog owner.");
    HANDLE writer = CreateFileW(source.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, 0, nullptr);
    const DWORD status = GetLastError();
    if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
    check(writer == INVALID_HANDLE_VALUE && status == ERROR_SHARING_VIOLATION, "Native save did not protect the source.");
    PostMessageW(GetDlgItem(dialog, IDCANCEL), BM_CLICK, 0, 0);
    wait([&] { return !IsWindow(dialog); }, "Native save dialog did not close.");
}

struct Child {
    PROCESS_INFORMATION info{};

    ~Child() {
        if (!info.hProcess) return;
        if (WaitForSingleObject(info.hProcess, 0) == WAIT_TIMEOUT) {
            TerminateProcess(info.hProcess, 1);
            WaitForSingleObject(info.hProcess, 4000);
        }
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
    }
};

struct PrivateDesktop {
    HDESK original = GetThreadDesktop(GetCurrentThreadId());
    std::wstring name = L"DocxReaderTest" + std::to_wstring(GetCurrentProcessId());
    HDESK handle = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);

    ~PrivateDesktop() {
        if (handle) {
            SetThreadDesktop(original);
            CloseDesktop(handle);
        }
    }
};

}

int wmain(int argc, wchar_t** argv) {
    try {
        check(argc == 4, "Expected a portable Notepad++.exe, fixtures directory and light/dark mode.");
        testPreviewTransaction();
        const auto executable = std::filesystem::absolute(argv[1]);
        const auto fixtures = std::filesystem::absolute(argv[2]);
        const std::wstring_view mode(argv[3]);
        const bool dark = mode == L"dark";
        const bool baseline = mode == L"baseline";
        PrivateDesktop desktop;
        check(desktop.handle && SetThreadDesktop(desktop.handle), "Could not create the private GUI test desktop.");
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.lpDesktop = desktop.name.data();
        const auto structure = (fixtures / L"structure.docx").native();
        const auto unicode = (fixtures / L"Český dokument.docx").native();
        auto args = L"\"" + executable.native() + L"\" -multiInst";
        if (baseline || dark) args += L" -nosession";
        if (!baseline) args += dark ? L" -pluginMessage=\"DocxReader_Open=" + unicode + L";DocxReader_Open=" + structure + L"\"" :
                                      L" \"" + unicode + L"\" \"" + structure + L"\"";
        Child child;
        check(CreateProcessW(executable.c_str(), args.data(), nullptr, nullptr, FALSE, 0, nullptr,
                             executable.parent_path().c_str(), &startup, &child.info), "Could not launch portable Notepad++.");
        monitoredPid = child.info.dwProcessId;
        HWND window = nullptr;
        wait([&] {
            DWORD status = 0;
            if (GetExitCodeProcess(child.info.hProcess, &status) && status != STILL_ACTIVE)
                throw std::runtime_error("Notepad++ exited during startup with code " + std::to_string(status) + '.');
            window = topWindow(child.info.dwProcessId, L"Notepad++");
            return window != nullptr && GetMenu(window);
        },
             "Notepad++ did not show its main window.");
        if (baseline) {
            const auto control = executable.parent_path() / L"ctrl-o-control.txt";
            std::ofstream(control) << "shortcut control";
            controlOpen(window, monitoredPid, control);
            wait([&] { return contents(editor(window)) == "shortcut control"; }, "Baseline Ctrl+O failed.");
            PostMessageW(window, WM_CLOSE, 0, 0);
            check(WaitForSingleObject(child.info.hProcess, 12000) == WAIT_OBJECT_0, "Baseline Notepad++ failed to close.");
            std::cout << "PASS baseline Notepad++ startup and exit\n";
            return 0;
        }
        const auto menu = findMenu(GetMenu(window), L"DocxReader");
        check(menu != nullptr, "The DocxReader plugin submenu is missing.");
        const auto open = menuItem(menu, L"Open DOCX");
        const auto reload = menuItem(menu, L"Reload Document");
        const auto txt = menuItem(menu, L"Export as TXT");
        const auto md = menuItem(menu, L"Export as Markdown");
        const auto settings = menuItem(menu, L"Settings…");
        const auto about = menuItem(menu, L"About");
        check(open && reload && txt && md && settings && about, "DocxReader commands were not registered.");
        check((send(window, NPPM_ISDARKMODEENABLED) != 0) == dark, "Notepad++ did not start in the expected colour mode.");
        const auto view = editor(window);
        wait([&] { return title(window).starts_with(L"structure.docx") && send(view, SCI_GETLENGTH) > 0; },
             "Notepad++ did not display the detached structured preview.");
        const auto structuredId = send(window, NPPM_GETCURRENTBUFFERID);
        const auto structuredTab = send(window, NPPM_GETCURRENTDOCINDEX, 0, MAIN_VIEW);
        check(contents(view).find("Left [OBRÁZEK: original.png] right") != std::string::npos, "Structured preview has missing text.");
        check(send(view, SCI_GETREADONLY) && !send(view, SCI_GETMODIFY), "Preview is writable or dirty.");
        check(send(window, NPPM_GETBUFFERLANGTYPE, structuredId) == L_TEXT &&
              send(window, NPPM_GETBUFFERENCODING, structuredId) == 4 &&
              send(window, NPPM_GETBUFFERFORMAT, structuredId) == 2, "Preview has incorrect language or encoding settings.");
        check(send(window, NPPM_GETNBOPENFILES, 0, ALL_OPEN_FILES) >= 2, "Multiple previews were not kept open.");
        check(structuredTab > 0, "Structured preview was expected after the Unicode preview.");
        send(window, NPPM_ACTIVATEDOC, MAIN_VIEW, structuredTab - 1);
        wait([&] { return title(window).starts_with(L"Český dokument.docx") && send(view, SCI_GETLENGTH) > 0; },
             "Could not activate the Unicode DOCX preview.");
        check(contents(view) == "Příliš žluťoučký kůň 🐎\n" && send(view, SCI_GETREADONLY) && !send(view, SCI_GETMODIFY),
              "Unicode document did not remain intact after switching tabs.");
        std::cout << "PASS plugin loading, menu, CLI ingress, concurrent tabs, Unicode and read-only buffers\n";

        send(window, NPPM_ACTIVATEDOC, MAIN_VIEW, structuredTab);
        postCommand(window, settings);
        HWND dialog = nullptr;
        wait([&] { dialog = topWindow(child.info.dwProcessId, L"DocxReader Settings"); return dialog != nullptr; },
             "Native settings dialog did not open.");
        const auto alt = GetDlgItem(dialog, 1002);
        check(alt != nullptr, "Image alt-text checkbox is missing.");
        send(alt, BM_SETCHECK, BST_CHECKED);
        postCommand(dialog, IDOK);
        wait([&] { return !IsWindow(dialog); }, "Settings dialog did not close.");
        send(window, WM_COMMAND, reload);
        send(window, NPPM_ACTIVATEDOC, MAIN_VIEW, structuredTab - 1);
        const auto switchedAt = GetTickCount64();
        wait([&] {
            check(contents(view) == "Příliš žluťoučký kůň 🐎\n", "Inactive reload changed the other tab.");
            return GetTickCount64() - switchedAt >= 200;
        }, "Inactive reload check timed out.");
        send(window, NPPM_ACTIVATEDOC, MAIN_VIEW, structuredTab);
        wait([&] { return contents(view).find("Alternative text") != std::string::npos; }, "Reload did not apply saved options.");
        check(send(window, NPPM_GETCURRENTBUFFERID) == structuredId && send(view, SCI_GETREADONLY) &&
              !send(view, SCI_GETMODIFY), "Reload changed the buffer identity or read-only/clean state.");
        std::cout << "PASS settings in " << (dark ? "dark" : "light")
                  << " mode, in-place asynchronous reload and clean buffer state\n";

        const auto beforeFailure = contents(view);
        HANDLE held = CreateFileW(structure.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        OVERLAPPED range{};
        check(held != INVALID_HANDLE_VALUE && LockFileEx(held, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
              0, 1, 0, &range), "Cannot simulate a read failure on the test copy.");
        postCommand(window, reload);
        HWND reloadError = nullptr;
        wait([&] {
            reloadError = topWindow(child.info.dwProcessId, L"DocxReader");
            return reloadError && title(reloadError) == L"DocxReader";
        }, "Missing-source reload did not report a failure.");
        PostMessageW(reloadError, WM_CLOSE, 0, 0);
        wait([&] { return !IsWindow(reloadError); }, "Could not dismiss reload failure.");
        CloseHandle(held);
        check(contents(view) == beforeFailure && send(view, SCI_GETREADONLY) && !send(view, SCI_GETMODIFY),
              "Failed reload disturbed the last good preview.");
        std::cout << "PASS inactive reload and failed reload preserve the correct buffers\n";
        verifySaveProtection(window, child.info.dwProcessId, IDM_FILE_SAVEAS, structure);
        verifySaveProtection(window, child.info.dwProcessId, IDM_FILE_SAVECOPYAS, structure);
        std::cout << "PASS native Save As and Save a Copy As source write protection\n";

        const auto text = executable.parent_path() / L"exported.txt";
        const auto markdown = executable.parent_path() / L"exported.md";
        choose(window, child.info.dwProcessId, txt, L"Export as TXT", text);
        wait([&] { return std::filesystem::exists(text); }, "The native TXT export was not produced at the selected path.");
        choose(window, child.info.dwProcessId, md, L"Export as Markdown", markdown);
        wait([&] { return std::filesystem::exists(markdown); }, "The native Markdown export was not produced at the selected path.");
        check(readFile(text).find("## A heading") == std::string::npos, "TXT export contains Markdown headings.");
        check(readFile(markdown).find("## A heading") != std::string::npos, "Markdown export lacks its heading.");
        std::cout << "PASS native export dialogs and both output formats\n";

        postCommand(window, IDM_VIEW_CLONE_TO_ANOTHER_VIEW);
        wait([&] { return (send(window, NPPM_GETPOSFROMBUFFERID, structuredId, SUB_VIEW) >> 30) == SUB_VIEW; },
             "Cloned preview was not in the secondary view.");
        postCommand(window, IDM_FILE_CLOSE);
        wait([&] { return send(window, NPPM_GETCURRENTBUFFERID) == structuredId &&
                           (send(window, NPPM_GETPOSFROMBUFFERID, structuredId, SUB_VIEW) >> 30) == MAIN_VIEW; },
             "Original view did not survive closing the clone.");
        choose(window, child.info.dwProcessId, txt, L"Export as TXT", executable.parent_path() / L"after-clone.txt");
        check(readFile(executable.parent_path() / L"after-clone.txt") == readFile(text), "Clone lost export state.");
        std::cout << "PASS closed clone preserves original preview and exports\n";
        postCommand(window, IDM_FILE_CLOSE);
        wait([&] { return title(window).starts_with(L"Český dokument.docx"); },
             "Closing the first preview failed or showed an unexpected save dialog.");
        postCommand(window, IDM_FILE_CLOSE);
        wait([&] { return !title(window).starts_with(L"Český dokument.docx"); },
             "Closing the second preview failed or showed an unexpected save dialog.");
        choose(window, child.info.dwProcessId, open, L"Open DOCX", fixtures / L"simple.docx");
        wait([&] { return title(window).starts_with(L"simple.docx") && send(view, SCI_GETLENGTH) > 0; },
             "The native Open DOCX command did not create a preview.");
        check(contents(view) == "Hello from DocxReader.\n", "The native Open DOCX command displayed incorrect text.");
        const auto simpleId = send(window, NPPM_GETCURRENTBUFFERID);
        const auto tabCount = send(window, NPPM_GETNBOPENFILES, 0, ALL_OPEN_FILES);
        choose(window, child.info.dwProcessId, IDM_FILE_OPEN, L"Open", fixtures / L"simple.docx");
        wait([&] { return send(window, NPPM_GETCURRENTBUFFERID) == simpleId &&
            send(window, NPPM_GETNBOPENFILES, 0, ALL_OPEN_FILES) == tabCount; }, "Native Open duplicated the preview.");
        send(window, WM_COMMAND, IDM_EDIT_TOGGLEREADONLY);
        check(send(view, SCI_GETREADONLY), "Read-only preview was unlocked.");
        send(window, WM_COMMAND, IDM_FILE_SAVE);
        send(window, WM_COMMAND, IDM_FILE_SAVEALL);
        choose(window, child.info.dwProcessId, IDM_FILE_OPEN, L"Open", fixtures / L"corrupt.docx");
        HWND error = nullptr;
        wait([&] { error = topWindow(child.info.dwProcessId, L"DocxReader"); return error && title(error) == L"DocxReader"; },
             "A corrupt document did not show the plugin error dialog.");
        check(PostMessageW(error, WM_CLOSE, 0, 0), "Could not acknowledge the plugin error.");
        wait([&] { return !IsWindow(error); }, "The plugin error dialog did not close.");
        check(contents(view) == "Hello from DocxReader.\n", "Opening a corrupt document disturbed the existing preview.");
        std::cout << "PASS native open dialog and recovery from a corrupt DOCX\n";
        controlOpen(window, child.info.dwProcessId, unicode);
        wait([&] { return title(window).starts_with(L"Český dokument.docx") && send(view, SCI_GETLENGTH) > 0; },
             "Ctrl+O did not produce a preview.");
        check(contents(view) == "Příliš žluťoučký kůň 🐎\n", "Ctrl+O produced incorrect text.");
        dropFile(window, structure);
        wait([&] { return title(window).starts_with(L"structure.docx") && send(view, SCI_GETLENGTH) > 0; },
             "The shell drop did not produce a preview.");
        check(contents(view).find("Alternative text") != std::string::npos && send(view, SCI_GETREADONLY),
              "Shell drop did not show the expected read-only content.");
        const auto alias = fixtures / L"other/alias.docx";
        for (DWORD access : {DWORD(GENERIC_WRITE), DWORD(DELETE)}) {
            const auto path = access == DELETE ? std::filesystem::path(structure) : alias;
            const HANDLE h = CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                         nullptr, OPEN_EXISTING, 0, nullptr);
            check(h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION,
                  "Original can be replaced or its bytes written through a hard link.");
        }
        const auto original = send(window, NPPM_GETCURRENTBUFFERID);
        dropFile(window, fixtures / L"other/structure.DOCX");
        wait([&] { return title(window).starts_with(L"structure.DOCX [2]") && send(view, SCI_GETLENGTH) > 0; },
             "Uppercase extension or duplicate filename was not handled.");
        check(contents(view) == "Hello from DocxReader.\n", "Same-named documents were confused.");
        send(window, WM_COMMAND, IDM_FILE_CLOSE);
        const auto originalPos = send(window, NPPM_GETPOSFROMBUFFERID, original, MAIN_VIEW);
        send(window, NPPM_ACTIVATEDOC, MAIN_VIEW, originalPos & 0x3fffffff);
        const auto ordinary = executable.parent_path() / L"ordinary.txt";
        std::ofstream(ordinary) << "plain";
        dropFile(window, ordinary);
        wait([&] { return title(window).find(L"ordinary.txt") != std::wstring::npos; }, "Ordinary file did not open.");
        const auto ordinaryId = send(window, NPPM_GETCURRENTBUFFERID);
        check(!send(view, SCI_GETREADONLY) && contents(view) == "plain", "Plugin took over an ordinary file.");
        send(view, SCI_GOTOPOS, 5);
        send(view, WM_CHAR, '!', 1);
        dropFile(window, structure);
        wait([&] { return send(window, NPPM_GETCURRENTBUFFERID) == original; }, "Repeated drop lost the preview.");
        const auto ordinaryPos = send(window, NPPM_GETPOSFROMBUFFERID, ordinaryId, MAIN_VIEW);
        send(window, NPPM_ACTIVATEDOC, MAIN_VIEW, ordinaryPos & 0x3fffffff);
        check(contents(view) == "plain!" && send(view, SCI_GETMODIFY), "DOCX conversion altered an unsaved text file.");
        send(window, WM_COMMAND, IDM_FILE_SAVE);
        send(window, WM_COMMAND, IDM_FILE_CLOSE);
        const auto returnPos = send(window, NPPM_GETPOSFROMBUFFERID, original, MAIN_VIEW);
        send(window, NPPM_ACTIVATEDOC, MAIN_VIEW, returnPos & 0x3fffffff);
        std::cout << "PASS Ctrl+O and Windows shell file drop\n";
        if (!dark) {
            send(window, WM_COMMAND, IDM_VIEW_CLONE_TO_ANOTHER_VIEW);
            check(send(window, NPPM_GETCURRENTVIEW) == SUB_VIEW, "Could not clone the preview for session restore.");
        }
        PostMessageW(window, WM_CLOSE, 0, 0);
        check(WaitForSingleObject(child.info.hProcess, 12000) == WAIT_OBJECT_0,
              "Notepad++ did not shut down cleanly.");
        DWORD exit = 1;
        check(GetExitCodeProcess(child.info.hProcess, &exit) && exit == 0, "Notepad++ exited with an error.");
        if (!dark) {
            Child restarted;
            auto restart = L"\"" + executable.native() + L"\" -multiInst";
            check(CreateProcessW(executable.c_str(), restart.data(), nullptr, nullptr, FALSE, 0, nullptr,
                                 executable.parent_path().c_str(), &startup, &restarted.info), "Cannot restart the session.");
            monitoredPid = restarted.info.dwProcessId;
            wait([&] {
                window = topWindow(monitoredPid, L"Notepad++");
                return window && title(window).starts_with(L"structure.docx") && send(window, NPPM_GETCURRENTVIEW) == SUB_VIEW &&
                    (send(window, NPPM_GETPOSFROMBUFFERID, send(window, NPPM_GETCURRENTBUFFERID), MAIN_VIEW) >> 30) == MAIN_VIEW;
            }, "Restart did not restore the selected DOCX preview.");
            const auto restoredId = send(window, NPPM_GETCURRENTBUFFERID);
            const auto restoredPos = send(window, NPPM_GETPOSFROMBUFFERID, restoredId, MAIN_VIEW);
            send(window, WM_COMMAND, IDM_FILE_CLOSE);
            send(window, NPPM_ACTIVATEDOC, MAIN_VIEW, restoredPos & 0x3fffffff);
            wait([&] { return send(window, NPPM_GETCURRENTBUFFERID) == restoredId &&
                send(editor(window), SCI_GETREADONLY) && send(editor(window), SCI_GETLENGTH) > 0; },
                "Restored clone did not survive closing the other view.");
            check(contents(editor(window)).find("Alternative text") != std::string::npos, "Incorrect restored content.");
            check(send(window, NPPM_GETNBOPENFILES, 0, ALL_OPEN_FILES) >= 3, "Restored session lost documents.");
            PostMessageW(window, WM_CLOSE, 0, 0);
            check(WaitForSingleObject(restarted.info.hProcess, 12000) == WAIT_OBJECT_0, "Restored host failed to exit.");
            std::cout << "PASS native session shutdown, restart and DOCX restoration\n";
            const auto folder = executable.parent_path();
            std::filesystem::copy_file(folder / L"recovery-session.xml", folder / L"session.xml",
                                       std::filesystem::copy_options::overwrite_existing);
            Child recovery;
            restart = L"\"" + executable.native() + L"\" -multiInst";
            check(CreateProcessW(executable.c_str(), restart.data(), nullptr, nullptr, FALSE, 0, nullptr,
                                 folder.c_str(), &startup, &recovery.info), "Cannot start the recovery session.");
            monitoredPid = recovery.info.dwProcessId;
            HWND warning = nullptr;
            wait([&] { warning = topWindow(monitoredPid, L"DocxReader"); return warning && title(warning) == L"DocxReader"; },
                 "Dirty DOCX snapshot did not receive recovery treatment.");
            PostMessageW(warning, WM_CLOSE, 0, 0);
            wait([&] { window = topWindow(monitoredPid, L"Notepad++"); return !IsWindow(warning) && window; },
                 "Could not inspect recovered buffer.");
            check(contents(editor(window)) == "Unsaved session recovery text" && send(editor(window), SCI_GETREADONLY),
                  "Unsaved DOCX snapshot was discarded or left writable.");
            PostMessageW(window, WM_CLOSE, 0, 0);
            check(WaitForSingleObject(recovery.info.hProcess, 12000) == WAIT_OBJECT_0, "Recovery host failed to exit.");
            std::cout << "PASS unsaved DOCX snapshot retained read-only\n";
        }
        std::cout << "PASS no TCP/UDP endpoints observed in " << networkSamples << " IPv4/IPv6 samples\n";
        std::cout << "PASS closing previews without saving and Notepad++ shutdown\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " (Win32 " << GetLastError() << ")\n";
        return 1;
    }
}
