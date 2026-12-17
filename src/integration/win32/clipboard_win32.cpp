// DynaCopy - Windows CF_HDROP clipboard reader.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dynacopy/clipboard.h"

#include <string>
#include <vector>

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
#include <shellapi.h>

namespace dynacopy {
namespace clipboard {
namespace {

std::string utf8(const std::wstring& value) {
    if (value.empty()) {
        return std::string();
    }
    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, value.data(),
                                             static_cast<int>(value.size()), nullptr, 0,
                                             nullptr, nullptr);
    if (needed <= 0) {
        return std::string();
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                          &out[0], needed, nullptr, nullptr);
    return out;
}

}  // namespace

bool read_files(Files& files, std::string& error) {
    files = Files{};
    error.clear();
    if (::OpenClipboard(nullptr) == 0) {
        error = "OpenClipboard failed";
        return false;
    }
    HANDLE drop_handle = ::GetClipboardData(CF_HDROP);
    if (drop_handle == nullptr) {
        ::CloseClipboard();
        return false;
    }
    HDROP drop = static_cast<HDROP>(drop_handle);
    const UINT count = ::DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < count; ++i) {
        const UINT length = ::DragQueryFileW(drop, i, nullptr, 0);
        if (length == 0) {
            continue;
        }
        std::wstring path(length + 1, L'\0');
        const UINT copied = ::DragQueryFileW(drop, i, &path[0], length + 1);
        if (copied > 0) {
            path.resize(copied);
            files.paths.push_back(utf8(path));
        }
    }

    const UINT effect_format = ::RegisterClipboardFormatW(L"Preferred DropEffect");
    if (effect_format != 0) {
        HANDLE effect_handle = ::GetClipboardData(effect_format);
        if (effect_handle != nullptr) {
            const DWORD* effect = static_cast<const DWORD*>(::GlobalLock(effect_handle));
            if (effect != nullptr) {
                files.operation = operation_from_dropeffect(*effect);
                ::GlobalUnlock(effect_handle);
            }
        }
    }
    if (files.operation == Operation::Unknown) {
        files.operation = Operation::Copy;
    }
    ::CloseClipboard();
    if (files.paths.empty()) {
        error = "clipboard contains no files";
        return false;
    }
    return true;
}

}  // namespace clipboard
}  // namespace dynacopy
