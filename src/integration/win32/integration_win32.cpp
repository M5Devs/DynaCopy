// DynaCopy - Windows per-user / machine shell integration.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Registry-only registration: no explorer.exe hooking, no DLL injection. The
// shell extension DLL implements the documented IShellExtInit/IContextMenu
// interfaces and is registered under Software\Classes.

#include "dynacopy/integration.h"

#include <cstdlib>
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
#include <shlobj.h>
#include <shobjidl.h>

namespace dynacopy {
namespace integration {
namespace {

constexpr const wchar_t* kClsid = L"{7A3B2D4E-9C61-4F1D-9B4E-D1A5C2E8F301}";
constexpr const wchar_t* kHandlerName = L"DynaCopy";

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

std::wstring widen(const std::string& value) {
    if (value.empty()) {
        return std::wstring();
    }
    const int needed = ::MultiByteToWideChar(CP_UTF8, 0, value.data(),
                                             static_cast<int>(value.size()), nullptr, 0);
    if (needed <= 0) {
        return std::wstring();
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                          &out[0], needed);
    return out;
}

std::string env_value(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
}

HKEY root_key(const Options& options) {
    return options.system ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
}

bool key_exists(HKEY root, const std::wstring& subkey) {
    HKEY key = nullptr;
    const LONG status = ::RegOpenKeyExW(root, subkey.c_str(), 0, KEY_READ, &key);
    if (status == ERROR_SUCCESS) {
        ::RegCloseKey(key);
        return true;
    }
    return false;
}

bool set_value(HKEY root, const std::wstring& subkey, const std::wstring& name,
               const std::wstring& value, Result& result) {
    HKEY key = nullptr;
    DWORD disposition = 0;
    const LONG status = ::RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0,
                                          KEY_WRITE, nullptr, &key, &disposition);
    if (status != ERROR_SUCCESS) {
        result.ok = false;
        result.errors.push_back("registry create failed: " + utf8(subkey));
        return false;
    }
    const DWORD bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    const LONG set_status = ::RegSetValueExW(
        key, name.empty() ? nullptr : name.c_str(), 0, REG_SZ,
        reinterpret_cast<const BYTE*>(value.c_str()), bytes);
    ::RegCloseKey(key);
    if (set_status != ERROR_SUCCESS) {
        result.ok = false;
        result.errors.push_back("registry write failed: " + utf8(subkey));
        return false;
    }
    result.paths.push_back(utf8(subkey));
    return true;
}

bool set_dword(HKEY root, const std::wstring& subkey, const std::wstring& name,
               DWORD value, Result& result) {
    HKEY key = nullptr;
    DWORD disposition = 0;
    const LONG status = ::RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0,
                                          KEY_WRITE, nullptr, &key, &disposition);
    if (status != ERROR_SUCCESS) {
        result.ok = false;
        result.errors.push_back("registry create failed: " + utf8(subkey));
        return false;
    }
    const LONG set_status = ::RegSetValueExW(
        key, name.c_str(), 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value),
        sizeof(value));
    ::RegCloseKey(key);
    if (set_status != ERROR_SUCCESS) {
        result.ok = false;
        result.errors.push_back("registry write failed: " + utf8(subkey));
        return false;
    }
    result.paths.push_back(utf8(subkey));
    return true;
}

bool delete_tree(HKEY root, const std::wstring& subkey) {
    HKEY key = nullptr;
    if (::RegOpenKeyExW(root, subkey.c_str(), 0, KEY_READ | KEY_WRITE, &key) !=
        ERROR_SUCCESS) {
        return false;
    }
    std::vector<std::wstring> children;
    wchar_t name[512];
    DWORD index = 0;
    for (;;) {
        DWORD length = static_cast<DWORD>(sizeof(name) / sizeof(name[0]));
        const LONG status = ::RegEnumKeyExW(key, index, name, &length, nullptr,
                                            nullptr, nullptr, nullptr);
        if (status != ERROR_SUCCESS) {
            break;
        }
        children.emplace_back(name, length);
        ++index;
    }
    ::RegCloseKey(key);
    for (const std::wstring& child : children) {
        delete_tree(root, subkey + L"\\" + child);
    }
    return ::RegDeleteKeyW(root, subkey.c_str()) == ERROR_SUCCESS;
}

bool delete_value(HKEY root, const std::wstring& subkey, const std::wstring& name) {
    HKEY key = nullptr;
    if (::RegOpenKeyExW(root, subkey.c_str(), 0, KEY_SET_VALUE, &key) !=
        ERROR_SUCCESS) {
        return false;
    }
    const LONG status = ::RegDeleteValueW(key, name.c_str());
    ::RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

std::wstring module_directory() {
    wchar_t path[MAX_PATH + 1] = {0};
    const DWORD length = ::GetModuleFileNameW(nullptr, path, MAX_PATH + 1);
    if (length == 0 || length >= MAX_PATH + 1) {
        return std::wstring();
    }
    std::wstring result(path, length);
    const std::size_t slash = result.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : result.substr(0, slash);
}

std::wstring shell_dll_path(const Environment& environment) {
    if (!environment.app_dir.empty()) {
        return widen(environment.app_dir) + L"\\dynacopy_shell.dll";
    }
    const std::wstring directory = module_directory();
    return directory.empty() ? L"dynacopy_shell.dll"
                             : directory + L"\\dynacopy_shell.dll";
}

std::wstring agent_path(const Environment& environment) {
    if (!environment.app_dir.empty()) {
        return widen(environment.app_dir) + L"\\dynacopy-agent.exe";
    }
    const std::wstring directory = module_directory();
    return directory.empty() ? L"dynacopy-agent.exe"
                             : directory + L"\\dynacopy-agent.exe";
}

std::wstring gui_path(const Environment& environment) {
    if (!environment.app_dir.empty()) {
        return widen(environment.app_dir) + L"\\dynacopy-gui.exe";
    }
    const std::wstring directory = module_directory();
    return directory.empty() ? L"dynacopy-gui.exe"
                             : directory + L"\\dynacopy-gui.exe";
}

std::wstring sendto_shortcut_path() {
    wchar_t directory[MAX_PATH] = {0};
    if (::SHGetFolderPathW(nullptr, CSIDL_SENDTO, nullptr, SHGFP_TYPE_CURRENT,
                           directory) != S_OK) {
        return std::wstring();
    }
    return std::wstring(directory) + L"\\DynaCopy.lnk";
}

bool create_sendto_shortcut(const Environment& environment, Result& result) {
    const std::wstring shortcut = sendto_shortcut_path();
    if (shortcut.empty()) {
        return false;
    }
    const HRESULT initialized = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IShellLinkW* link = nullptr;
    HRESULT status = ::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                        IID_IShellLinkW,
                                        reinterpret_cast<void**>(&link));
    if (SUCCEEDED(status) && link != nullptr) {
        link->SetPath(gui_path(environment).c_str());
        link->SetArguments(L"--src");
        link->SetDescription(L"Copy selected files with DynaCopy");
        IPersistFile* file = nullptr;
        status = link->QueryInterface(IID_IPersistFile,
                                      reinterpret_cast<void**>(&file));
        if (SUCCEEDED(status) && file != nullptr) {
            status = file->Save(shortcut.c_str(), TRUE);
            file->Release();
        }
        link->Release();
    }
    if (SUCCEEDED(initialized)) {
        ::CoUninitialize();
    }
    if (FAILED(status)) {
        result.ok = false;
        result.errors.push_back("cannot create Send To shortcut");
        return false;
    }
    result.paths.push_back(utf8(shortcut));
    return true;
}

std::vector<std::wstring> handler_keys() {
    return {
        L"Software\\Classes\\*\\shellex\\ContextMenuHandlers\\DynaCopy",
        L"Software\\Classes\\Directory\\shellex\\ContextMenuHandlers\\DynaCopy",
        L"Software\\Classes\\Directory\\Background\\shellex\\ContextMenuHandlers\\DynaCopy",
        L"Software\\Classes\\Folder\\shellex\\ContextMenuHandlers\\DynaCopy",
        L"Software\\Classes\\Directory\\shellex\\DragDropHandlers\\DynaCopy",
        L"Software\\Classes\\Folder\\shellex\\DragDropHandlers\\DynaCopy",
    };
}

}  // namespace

Environment default_environment() {
    Environment env;
    env.home = env_value("USERPROFILE");
    env.xdg_data_home = env_value("APPDATA");
    env.xdg_config_home = env_value("LOCALAPPDATA");
    return env;
}

std::string shell_aliases_text() {
    return "# DynaCopy shell helpers are Unix-style; on Windows use the GUI or\n"
           "# the Explorer context-menu integration.\n";
}

Result install(const Environment& environment, const Options& options) {
    Result result;
    HKEY root = root_key(options);
    const std::wstring clsid_key = std::wstring(L"Software\\Classes\\CLSID\\") + kClsid;
    if (!set_value(root, clsid_key, L"", L"DynaCopy Shell Extension", result)) {
        return result;
    }
    if (!set_value(root, clsid_key + L"\\InprocServer32", L"",
                   shell_dll_path(environment), result)) {
        return result;
    }
    set_value(root, clsid_key + L"\\InprocServer32", L"ThreadingModel", L"Apartment",
              result);

    for (const std::wstring& key : handler_keys()) {
        set_value(root, key, L"", kClsid, result);
    }
    if (options.make_default) {
        set_dword(root, L"Software\\DynaCopy\\Integration", L"MakeDefault", 1, result);
    }
    set_value(root, L"Software\\DynaCopy\\Integration", L"InstallRoot",
              options.system ? L"HKLM" : L"HKCU", result);
    set_value(root, L"Software\\DynaCopy\\Integration", L"Dll",
              shell_dll_path(environment), result);

    if (options.intercept_paste) {
        const std::wstring run_key =
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
        const std::wstring agent = agent_path(environment);
        const std::wstring command = L"\"" + agent + L"\" --watch";
        set_value(root, run_key, L"DynaCopyAgent", command, result);
        set_dword(root, L"Software\\DynaCopy\\Integration", L"InterceptPaste", 1,
                  result);
    }
    if (options.shell_aliases) {
        result.messages.push_back(
            "Windows does not use shell aliases; use dcp.cmd/dmv.cmd if desired.");
    }
    create_sendto_shortcut(environment, result);
    result.messages.push_back("DynaCopy Windows shell integration installed");
    return result;
}

Result uninstall(const Environment& environment, const Options& options) {
    (void)environment;
    Result result;
    HKEY root = root_key(options);
    for (const std::wstring& key : handler_keys()) {
        if (delete_tree(root, key)) {
            result.paths.push_back(utf8(key));
        }
    }
    const std::wstring clsid_key = std::wstring(L"Software\\Classes\\CLSID\\") + kClsid;
    if (delete_tree(root, clsid_key)) {
        result.paths.push_back(utf8(clsid_key));
    }
    const std::wstring run_key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    if (delete_value(root, run_key, L"DynaCopyAgent")) {
        result.paths.push_back(utf8(run_key) + "\\DynaCopyAgent");
    }
    const std::wstring integration = L"Software\\DynaCopy";
    if (delete_tree(root, integration)) {
        result.paths.push_back(utf8(integration));
    }
    const std::wstring shortcut = sendto_shortcut_path();
    if (!shortcut.empty() && ::DeleteFileW(shortcut.c_str()) != 0) {
        result.paths.push_back(utf8(shortcut));
    }
    result.messages.push_back("DynaCopy Windows shell integration uninstalled");
    return result;
}

Status status(const Environment& environment, const Options& options) {
    (void)environment;
    Status result;
    HKEY root = root_key(options);
    const std::wstring clsid_key = std::wstring(L"Software\\Classes\\CLSID\\") + kClsid;
    if (key_exists(root, clsid_key + L"\\InprocServer32")) {
        result.present.push_back(utf8(clsid_key) + "\\InprocServer32");
    } else {
        result.missing.push_back(utf8(clsid_key) + "\\InprocServer32");
    }
    for (const std::wstring& key : handler_keys()) {
        if (key_exists(root, key)) {
            result.present.push_back(utf8(key));
        } else {
            result.missing.push_back(utf8(key));
        }
    }
    const std::wstring shortcut = sendto_shortcut_path();
    if (!shortcut.empty() &&
        ::GetFileAttributesW(shortcut.c_str()) != INVALID_FILE_ATTRIBUTES) {
        result.present.push_back(utf8(shortcut));
    } else if (!shortcut.empty()) {
        result.missing.push_back(utf8(shortcut));
    }
    result.installed = !result.present.empty();
    result.details.push_back(result.installed ? "integration detected"
                                               : "integration not installed");
    return result;
}

}  // namespace integration
}  // namespace dynacopy
