// DynaCopy - lightweight Windows Ctrl+V interceptor.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// This is intentionally NOT an explorer.exe injected DLL. It installs a
// WH_KEYBOARD_LL hook and only swallows Ctrl+V when the foreground window is
// Explorer/Desktop and the clipboard contains a file list.

#include "dynacopy/clipboard.h"
#include "dynacopy/dynacopy.h"

#include "launcher.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwchar>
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
#include <ole2.h>
#include <oleauto.h>
#include <exdisp.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <winuser.h>

namespace {

#if !defined(VK_V)
#define VK_V 0x56
#endif
#if !defined(VK_C)
#define VK_C 0x43
#endif
#if !defined(VK_X)
#define VK_X 0x58
#endif

constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kMenuToggle = 1001;
constexpr UINT kMenuExit = 1002;

HHOOK g_hook = nullptr;
HWND g_window = nullptr;
bool g_enabled = true;
bool g_tray_added = false;
std::string g_app_dir;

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


bool is_explorer_window(HWND window) {
    wchar_t name[256] = {0};
    if (::GetClassNameW(window, name, 256) == 0) {
        return false;
    }
    return std::wcscmp(name, L"CabinetWClass") == 0 ||
           std::wcscmp(name, L"ExploreWClass") == 0 ||
           std::wcscmp(name, L"Progman") == 0 ||
           std::wcscmp(name, L"WorkerW") == 0;
}

std::string desktop_directory() {
    wchar_t path[MAX_PATH] = {0};
    if (::SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY | CSIDL_FLAG_CREATE,
                           nullptr, SHGFP_TYPE_CURRENT, path) == S_OK) {
        return utf8(path);
    }
    return std::string();
}

std::string explorer_directory(HWND foreground) {
    wchar_t class_name[256] = {0};
    ::GetClassNameW(foreground, class_name, 256);
    if (std::wcscmp(class_name, L"Progman") == 0 ||
        std::wcscmp(class_name, L"WorkerW") == 0) {
        return desktop_directory();
    }

    IShellWindows* windows = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER,
                                  IID_IShellWindows,
                                  reinterpret_cast<void**>(&windows))) ||
        windows == nullptr) {
        return std::string();
    }
    long count = 0;
    windows->get_Count(&count);
    std::string result;
    for (long i = 0; i < count; ++i) {
        VARIANT index;
        ::VariantInit(&index);
        index.vt = VT_I4;
        index.lVal = i;
        IDispatch* dispatch = nullptr;
        if (FAILED(windows->Item(index, &dispatch)) || dispatch == nullptr) {
            ::VariantClear(&index);
            continue;
        }
        IWebBrowser2* browser = nullptr;
        if (SUCCEEDED(dispatch->QueryInterface(IID_IWebBrowser2,
                                               reinterpret_cast<void**>(&browser))) &&
            browser != nullptr) {
            SHANDLE_PTR hwnd = 0;
            browser->get_HWND(&hwnd);
            if (reinterpret_cast<HWND>(hwnd) == foreground) {
                BSTR url = nullptr;
                if (SUCCEEDED(browser->get_LocationURL(&url)) && url != nullptr) {
                    wchar_t path[32768] = {0};
                    DWORD length = static_cast<DWORD>(
                        sizeof(path) / sizeof(path[0]));
                    if (SUCCEEDED(::PathCreateFromUrlW(url, path, &length, 0))) {
                        result = utf8(path);
                    }
                    ::SysFreeString(url);
                }
            }
            browser->Release();
        }
        dispatch->Release();
        ::VariantClear(&index);
        if (!result.empty()) {
            break;
        }
    }
    windows->Release();
    return result;
}

bool clear_clipboard() {
    if (::OpenClipboard(g_window) == 0) {
        return false;
    }
    const bool ok = ::EmptyClipboard() != 0;
    ::CloseClipboard();
    return ok;
}

bool handle_paste() {
    if (!g_enabled) {
        return false;
    }
    const HWND foreground = ::GetForegroundWindow();
    if (foreground == nullptr || !is_explorer_window(foreground)) {
        return false;
    }
    dynacopy::clipboard::Files files;
    std::string error;
    if (!dynacopy::clipboard::read_files(files, error)) {
        return false;
    }
    const std::string destination = explorer_directory(foreground);
    if (destination.empty()) {
        return false;
    }
    const bool move =
        files.operation == dynacopy::clipboard::Operation::Move;
    if (!dynacopy::integration::launcher::launch_gui(g_app_dir, files.paths,
                                                      destination, move, error)) {
        return false;
    }
    if (move) {
        clear_clipboard();
    }
    return true;
}

LRESULT CALLBACK keyboard_proc(int code, WPARAM wparam, LPARAM lparam) {
    if (code == HC_ACTION && g_enabled &&
        (wparam == WM_KEYDOWN || wparam == WM_SYSKEYDOWN)) {
        const KBDLLHOOKSTRUCT* key =
            reinterpret_cast<const KBDLLHOOKSTRUCT*>(lparam);
        if (key != nullptr &&
            (::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0 &&
            (::GetAsyncKeyState(VK_SHIFT) & 0x8000) == 0 &&
            (::GetAsyncKeyState(VK_MENU) & 0x8000) == 0) {
            if (key->vkCode == VK_V && handle_paste()) {
                return 1;
            }
            // VK_C / VK_X are deliberately passed through: Explorer populates
            // CF_HDROP and CFSTR_PREFERREDDROPEFFECT for us. Keeping them
            // explicit documents the Ctrl+C / Ctrl+X half of the flow.
            if (key->vkCode == VK_C || key->vkCode == VK_X) {
                return ::CallNextHookEx(g_hook, code, wparam, lparam);
            }
        }
    }
    return ::CallNextHookEx(g_hook, code, wparam, lparam);
}

void update_tray() {
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = g_window;
    data.uID = 1;
    data.uFlags = NIF_TIP | NIF_ICON;
    data.hIcon = ::LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    std::wstring tip = g_enabled ? L"DynaCopy agent (enabled)"
                                 : L"DynaCopy agent (disabled)";
    const std::size_t count = std::min<std::size_t>(tip.size(), 127);
    std::copy(tip.begin(), tip.begin() + static_cast<std::ptrdiff_t>(count), data.szTip);
    data.szTip[count] = L'\0';
    if (!g_tray_added) {
        data.uFlags |= NIF_MESSAGE;
        data.uCallbackMessage = kTrayMessage;
        g_tray_added = ::Shell_NotifyIconW(NIM_ADD, &data) != 0;
    } else {
        ::Shell_NotifyIconW(NIM_MODIFY, &data);
    }
}

void show_menu() {
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }
    ::AppendMenuW(menu, MF_STRING | (g_enabled ? MF_CHECKED : MF_UNCHECKED),
                  kMenuToggle, L"Enabled");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, kMenuExit, L"Exit");
    POINT point;
    ::GetCursorPos(&point);
    ::SetForegroundWindow(g_window);
    ::TrackPopupMenu(menu, TPM_RIGHTBUTTON, point.x, point.y, 0, g_window, nullptr);
    ::DestroyMenu(menu);
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam,
                             LPARAM lparam) {
    if (message == kTrayMessage) {
        if (LOWORD(lparam) == WM_RBUTTONUP || LOWORD(lparam) == WM_CONTEXTMENU) {
            show_menu();
        }
        return 0;
    }
    if (message == WM_COMMAND) {
        const UINT id = LOWORD(wparam);
        if (id == kMenuToggle) {
            g_enabled = !g_enabled;
            update_tray();
        } else if (id == kMenuExit) {
            ::DestroyWindow(window);
        }
        return 0;
    }
    if (message == WM_DESTROY) {
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(window, message, wparam, lparam);
}

}  // namespace

int main(int argc, char** argv) {
    bool once = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            std::printf(
                "Usage: dynacopy-agent [--once] [--watch] [--disabled]\n"
                "Ctrl+V interceptor for Explorer/Desktop file clipboards.\n");
            return 0;
        }
        if (std::strcmp(argv[i], "--version") == 0) {
            std::printf("DynaCopy agent %s\n", DYNACOPY_VERSION_STRING);
            return 0;
        }
        if (std::strcmp(argv[i], "--once") == 0) {
            once = true;
        } else if (std::strcmp(argv[i], "--disabled") == 0) {
            g_enabled = false;
        }
    }
    g_app_dir = dynacopy::integration::launcher::executable_directory(argv[0]);

    const HRESULT com_status = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (once) {
        const bool ok = handle_paste();
        if (SUCCEEDED(com_status)) {
            ::CoUninitialize();
        }
        return ok ? 0 : 1;
    }
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = ::GetModuleHandleW(nullptr);
    window_class.lpszClassName = L"DynaCopyAgentWindow";
    ::RegisterClassExW(&window_class);
    g_window = ::CreateWindowExW(0, window_class.lpszClassName, L"DynaCopy Agent",
                                 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                 window_class.hInstance, nullptr);
    if (g_window == nullptr) {
        if (SUCCEEDED(com_status)) {
            ::CoUninitialize();
        }
        return 1;
    }
    update_tray();

    g_hook = ::SetWindowsHookExW(WH_KEYBOARD_LL, keyboard_proc,
                                 ::GetModuleHandleW(nullptr), 0);
    if (g_hook == nullptr) {
        std::fprintf(stderr, "dynacopy-agent: SetWindowsHookExW failed (%lu)\n",
                     static_cast<unsigned long>(::GetLastError()));
    }

    MSG message;
    while (::GetMessageW(&message, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&message);
        ::DispatchMessageW(&message);
    }
    if (g_hook != nullptr) {
        ::UnhookWindowsHookEx(g_hook);
    }
    if (g_tray_added) {
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = g_window;
        data.uID = 1;
        ::Shell_NotifyIconW(NIM_DELETE, &data);
    }
    if (SUCCEEDED(com_status)) {
        ::CoUninitialize();
    }
    return 0;
}
