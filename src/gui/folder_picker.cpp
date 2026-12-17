// DynaCopy - small cross-platform folder picker used by the GUI.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "folder_picker.h"

#include <cstdio>
#include <string>
#include <utility>

#if defined(_WIN32)
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#if !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
#include <shlobj.h>

#include <cstdlib>
#else
#include <sys/wait.h>
#endif

namespace dynacopy {
namespace gui {
namespace {

#if !defined(_WIN32)
std::string trim_newline(std::string text) {
    while (!text.empty() &&
           (text.back() == '\n' || text.back() == '\r' || text.back() == ' ' ||
            text.back() == '\t')) {
        text.pop_back();
    }
    return text;
}

bool run_dialog_command(const char* command, std::string& path) {
    FILE* pipe = ::popen(command, "r");
    if (pipe == nullptr) {
        return false;
    }
    char buffer[4096] = {0};
    const char* read = std::fgets(buffer, sizeof(buffer), pipe);
    const int status = ::pclose(pipe);
    if (read == nullptr || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return false;
    }
    std::string result = trim_newline(buffer);
    if (result.empty()) {
        return false;
    }
    path = std::move(result);
    return true;
}
#endif

}  // namespace

bool pick_folder(std::string& path) {
#if defined(_WIN32)
    const HRESULT initialized = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool uninitialize = SUCCEEDED(initialized);

    wchar_t selected[MAX_PATH * 4] = {0};
    BROWSEINFOW browse{};
    browse.lpszTitle = L"Select a DynaCopy folder";
    browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE item = ::SHBrowseForFolderW(&browse);
    if (item == nullptr) {
        if (uninitialize) {
            ::CoUninitialize();
        }
        return false;
    }
    const bool got_path = ::SHGetPathFromIDListW(item, selected) != FALSE;
    ::CoTaskMemFree(item);
    if (uninitialize) {
        ::CoUninitialize();
    }
    if (!got_path) {
        return false;
    }
    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, selected, -1, nullptr, 0,
                                             nullptr, nullptr);
    if (needed <= 1) {
        return false;
    }
    std::string utf8(static_cast<std::size_t>(needed), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, selected, -1, &utf8[0], needed, nullptr,
                          nullptr);
    utf8.resize(static_cast<std::size_t>(needed - 1));
    path = std::move(utf8);
    return true;
#elif defined(__APPLE__)
    return run_dialog_command(
        "osascript -e 'POSIX path of (choose folder with prompt \"Select a "
        "DynaCopy folder\")' 2>/dev/null",
        path);
#else
    if (run_dialog_command(
            "zenity --file-selection --directory --title='Select a DynaCopy folder' "
            "2>/dev/null",
            path)) {
        return true;
    }
    if (run_dialog_command(
            "kdialog --getexistingdirectory \"$HOME\" --title 'Select a DynaCopy folder' "
            "2>/dev/null",
            path)) {
        return true;
    }
    return run_dialog_command(
        "qarma --file-selection --directory --title='Select a DynaCopy folder' "
        "2>/dev/null",
        path);
#endif
}

}  // namespace gui
}  // namespace dynacopy
