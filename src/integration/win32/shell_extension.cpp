// DynaCopy - native Windows COM shell extension.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Pure Win32/COM (no ATL/MFC). Implements IShellExtInit + IContextMenu for
// Directory\Background, *, Directory and Folder context menus and the documented
// DragDropHandlers registration. DllRegisterServer writes HKCU by default;
// DynaCopyRegisterServer(TRUE) is available to the integration manager for HKLM.

#include "dynacopy/clipboard.h"

#include <algorithm>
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
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <shellapi.h>

namespace {

const CLSID kClsid = {0x7a3b2d4e, 0x9c61, 0x4f1d,
                      {0x9b, 0x4e, 0xd1, 0xa5, 0xc2, 0xe8, 0xf3, 0x01}};
constexpr UINT kCopy = 1;
constexpr UINT kMove = 2;
constexpr UINT kPaste = 3;
constexpr UINT kCopyHere = 4;
constexpr UINT kMoveHere = 5;

HINSTANCE g_module = nullptr;
volatile LONG g_object_count = 0;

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

std::wstring quote(const std::wstring& value) {
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t ch : value) {
        if (ch == L'\\') {
            out += ch;
            ++backslashes;
            continue;
        }
        if (ch == L'"') {
            out.append(backslashes + 1, L'\\');
            out += ch;
            backslashes = 0;
            continue;
        }
        out += ch;
        backslashes = 0;
    }
    out.append(backslashes, L'\\');
    out += L"\"";
    return out;
}

std::wstring module_path() {
    wchar_t path[MAX_PATH * 4] = {0};
    const DWORD length = ::GetModuleFileNameW(g_module, path,
                                              static_cast<DWORD>(sizeof(path) /
                                                                 sizeof(path[0])));
    return length == 0 ? std::wstring() : std::wstring(path, length);
}

std::wstring gui_path() {
    const std::wstring module = module_path();
    const std::size_t slash = module.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        const std::wstring candidate = module.substr(0, slash) + L"\\dynacopy-gui.exe";
        if (::GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return candidate;
        }
    }
    return L"dynacopy-gui.exe";
}

bool launch_gui(const std::wstring& destination,
                const std::vector<std::wstring>& paths, bool move) {
    if (paths.empty() || destination.empty()) {
        return false;
    }
    std::wstring command = quote(gui_path()) + L" --mode ";
    command += move ? L"move" : L"copy";
    command += L" --auto-start --src";
    for (const std::wstring& path : paths) {
        command += L" " + quote(path);
    }
    command += L" --dst " + quote(destination);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');
    if (::CreateProcessW(nullptr, mutable_command.data(), nullptr, nullptr, FALSE,
                         CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &startup,
                         &process) == 0) {
        ::MessageBoxW(nullptr, L"Could not launch dynacopy-gui.exe.",
                      L"DynaCopy", MB_ICONERROR | MB_OK);
        return false;
    }
    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);
    return true;
}

std::wstring prompt_destination(HWND owner) {
    BROWSEINFOW info{};
    info.hwndOwner = owner;
    info.lpszTitle = L"Select the DynaCopy destination folder";
    info.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE idlist = ::SHBrowseForFolderW(&info);
    if (idlist == nullptr) {
        return std::wstring();
    }
    wchar_t path[MAX_PATH * 4] = {0};
    const bool ok = ::SHGetPathFromIDListW(idlist, path) != FALSE;
    ::CoTaskMemFree(idlist);
    return ok ? std::wstring(path) : std::wstring();
}

void extract_hdrop(IDataObject* data, std::vector<std::wstring>& paths) {
    if (data == nullptr) {
        return;
    }
    FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    if (data->GetData(&format, &medium) != S_OK) {
        return;
    }
    HDROP drop = static_cast<HDROP>(::GlobalLock(medium.hGlobal));
    if (drop != nullptr) {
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
                paths.push_back(path);
            }
        }
        ::GlobalUnlock(medium.hGlobal);
    }
    ::ReleaseStgMedium(&medium);
}

void extract_shell_idlist(IDataObject* data, std::wstring& owner_folder) {
    if (data == nullptr) {
        return;
    }
    const UINT format_id = ::RegisterClipboardFormatW(L"Shell IDList Array");
    if (format_id == 0) {
        return;
    }
    FORMATETC format{static_cast<CLIPFORMAT>(format_id), nullptr, DVASPECT_CONTENT, -1,
                     TYMED_HGLOBAL};
    STGMEDIUM medium{};
    if (data->GetData(&format, &medium) != S_OK) {
        return;
    }
    const CIDA* cida = static_cast<const CIDA*>(::GlobalLock(medium.hGlobal));
    if (cida != nullptr) {
        for (UINT i = 0; i < cida->cidl; ++i) {
            const BYTE* base = reinterpret_cast<const BYTE*>(cida);
            PCIDLIST_ABSOLUTE idlist =
                reinterpret_cast<PCIDLIST_ABSOLUTE>(base + cida->aoffset[i]);
            wchar_t path[MAX_PATH * 4] = {0};
            if (::SHGetPathFromIDListW(idlist, path)) {
                if (owner_folder.empty()) {
                    owner_folder = path;
                }
                break;
            }
        }
        ::GlobalUnlock(medium.hGlobal);
    }
    ::ReleaseStgMedium(&medium);
}

class DynaCopyShellExt : public IShellExtInit, public IContextMenu {
public:
    DynaCopyShellExt() { ::InterlockedIncrement(&g_object_count); }
    virtual ~DynaCopyShellExt() { ::InterlockedDecrement(&g_object_count); }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (ppv == nullptr) {
            return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_IShellExtInit) {
            *ppv = static_cast<IShellExtInit*>(this);
        } else if (riid == IID_IContextMenu) {
            *ppv = static_cast<IContextMenu*>(this);
        } else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(::InterlockedIncrement(&ref_));
    }

    STDMETHODIMP_(ULONG) Release() override {
        const LONG value = ::InterlockedDecrement(&ref_);
        if (value == 0) {
            delete this;
        }
        return static_cast<ULONG>(value);
    }

    STDMETHODIMP Initialize(LPCITEMIDLIST folder, IDataObject* data, HKEY) override {
        owner_ = ::GetActiveWindow();
        paths_.clear();
        owner_folder_.clear();
        if (folder != nullptr) {
            wchar_t path[MAX_PATH * 4] = {0};
            if (::SHGetPathFromIDListW(folder, path)) {
                owner_folder_ = path;
            }
        }
        extract_hdrop(data, paths_);
        if (owner_folder_.empty()) {
            extract_shell_idlist(data, owner_folder_);
        }
        if (!paths_.empty()) {
            owner_folder_ = std::wstring();
        }
        return S_OK;
    }

    STDMETHODIMP QueryContextMenu(HMENU menu, UINT index_menu, UINT id_first,
                                  UINT id_last, UINT flags) override {
        (void)flags;
        UINT count = 0;
        if (!paths_.empty()) {
            const UINT copy_id = id_first + kCopy;
            const UINT move_id = id_first + kMove;
            if (copy_id <= id_last) {
                ::InsertMenuW(menu, index_menu + count, MF_BYPOSITION | MF_STRING,
                              copy_id, L"Copy with DynaCopy...");
                ++count;
            }
            if (move_id <= id_last) {
                ::InsertMenuW(menu, index_menu + count, MF_BYPOSITION | MF_STRING,
                              move_id, L"Move with DynaCopy...");
                ++count;
            }
            if (id_first + kCopyHere <= id_last) {
                ::InsertMenuW(menu, index_menu + count, MF_BYPOSITION | MF_STRING,
                              id_first + kCopyHere, L"DynaCopy Here");
                ++count;
            }
            if (id_first + kMoveHere <= id_last) {
                ::InsertMenuW(menu, index_menu + count, MF_BYPOSITION | MF_STRING,
                              id_first + kMoveHere, L"DynaMove Here");
                ++count;
            }
        }
        if (id_first + kPaste <= id_last) {
            if (count != 0) {
                ::InsertMenuW(menu, index_menu + count, MF_BYPOSITION | MF_SEPARATOR,
                              0, nullptr);
                ++count;
            }
            ::InsertMenuW(menu, index_menu + count, MF_BYPOSITION | MF_STRING,
                          id_first + kPaste, L"Paste with DynaCopy");
            ++count;
        }
        return MAKE_HRESULT(SEVERITY_SUCCESS, 0, count);
    }

    STDMETHODIMP InvokeCommand(LPCMINVOKECOMMANDINFO info) override {
        if (info == nullptr || info->lpVerb == nullptr) {
            return E_INVALIDARG;
        }
        const UINT id = LOWORD(info->lpVerb);
        if (id == kCopy) {
            return invoke_copy_move(false, false);
        }
        if (id == kMove) {
            return invoke_copy_move(true, false);
        }
        if (id == kCopyHere) {
            return invoke_copy_move(false, true);
        }
        if (id == kMoveHere) {
            return invoke_copy_move(true, true);
        }
        if (id == kPaste) {
            return invoke_paste();
        }
        return E_INVALIDARG;
    }

    STDMETHODIMP GetCommandString(UINT_PTR id, UINT flags, UINT*, LPSTR name,
                                  UINT size) override {
        const wchar_t* text = nullptr;
        switch (id) {
            case kCopy: text = L"Copy with DynaCopy"; break;
            case kMove: text = L"Move with DynaCopy"; break;
            case kPaste: text = L"Paste with DynaCopy"; break;
            case kCopyHere: text = L"DynaCopy Here"; break;
            case kMoveHere: text = L"DynaMove Here"; break;
            default: return E_INVALIDARG;
        }
        if (name == nullptr || size == 0) {
            return E_POINTER;
        }
        if ((flags & GCS_VERBW) != 0 || (flags & GCS_HELPTEXTW) != 0) {
            const std::size_t text_size = std::wcslen(text);
            const std::size_t count = std::min<std::size_t>(text_size, size - 1);
            std::copy(text, text + count, reinterpret_cast<wchar_t*>(name));
            reinterpret_cast<wchar_t*>(name)[count] = L'\0';
        } else {
            const std::string narrow = utf8(text);
            const std::size_t count = std::min<std::size_t>(narrow.size(), size - 1);
            std::copy(narrow.begin(),
                      narrow.begin() + static_cast<std::ptrdiff_t>(count), name);
            name[count] = '\0';
        }
        return S_OK;
    }

private:
    HRESULT invoke_copy_move(bool move, bool use_owner_folder) {
        if (paths_.empty()) {
            return S_OK;
        }
        std::wstring destination = use_owner_folder ? owner_folder_ : std::wstring();
        if (destination.empty()) {
            destination = prompt_destination(owner_);
        }
        if (destination.empty()) {
            return S_OK;
        }
        launch_gui(destination, paths_, move);
        return S_OK;
    }

    HRESULT invoke_paste() {
        dynacopy::clipboard::Files files;
        std::string error;
        if (!dynacopy::clipboard::read_files(files, error)) {
            ::MessageBoxW(owner_, L"No file list was found on the clipboard.",
                          L"DynaCopy", MB_ICONINFORMATION | MB_OK);
            return S_OK;
        }
        std::vector<std::wstring> paths;
        for (const std::string& path : files.paths) {
            paths.push_back(widen(path));
        }
        std::wstring destination = owner_folder_;
        if (destination.empty()) {
            destination = prompt_destination(owner_);
        }
        if (!destination.empty()) {
            const bool move = files.operation == dynacopy::clipboard::Operation::Move;
            launch_gui(destination, paths, move);
            if (move && ::OpenClipboard(owner_) != 0) {
                ::EmptyClipboard();
                ::CloseClipboard();
            }
        }
        return S_OK;
    }

    LONG ref_ = 1;
    HWND owner_ = nullptr;
    std::vector<std::wstring> paths_;
    std::wstring owner_folder_;
};

class DynaCopyClassFactory : public IClassFactory {
public:
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (ppv == nullptr) {
            return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }

    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (outer != nullptr) {
            return CLASS_E_NOAGGREGATION;
        }
        auto* object = new DynaCopyShellExt();
        const HRESULT status = object->QueryInterface(riid, ppv);
        object->Release();
        return status;
    }
    STDMETHODIMP LockServer(BOOL) override { return S_OK; }
};

bool reg_set(HKEY root, const std::wstring& subkey, const std::wstring& name,
             const std::wstring& value) {
    HKEY key = nullptr;
    DWORD disposition = 0;
    if (::RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr,
                          &key, &disposition) != ERROR_SUCCESS) {
        return false;
    }
    const LONG status = ::RegSetValueExW(
        key, name.empty() ? nullptr : name.c_str(), 0, REG_SZ,
        reinterpret_cast<const BYTE*>(value.c_str()),
        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    ::RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

void register_handlers(HKEY root, bool system) {
    const std::wstring clsid = L"{7A3B2D4E-9C61-4F1D-9B4E-D1A5C2E8F301}";
    const std::wstring clsid_key = L"Software\\Classes\\CLSID\\" + clsid;
    const std::wstring dll = module_path();
    reg_set(root, clsid_key, L"", L"DynaCopy Shell Extension");
    reg_set(root, clsid_key + L"\\InprocServer32", L"", dll);
    reg_set(root, clsid_key + L"\\InprocServer32", L"ThreadingModel", L"Apartment");
    const wchar_t* handlers[] = {
        L"Software\\Classes\\*\\shellex\\ContextMenuHandlers\\DynaCopy",
        L"Software\\Classes\\Directory\\shellex\\ContextMenuHandlers\\DynaCopy",
        L"Software\\Classes\\Directory\\Background\\shellex\\ContextMenuHandlers\\DynaCopy",
        L"Software\\Classes\\Folder\\shellex\\ContextMenuHandlers\\DynaCopy",
        L"Software\\Classes\\Directory\\shellex\\DragDropHandlers\\DynaCopy",
        L"Software\\Classes\\Folder\\shellex\\DragDropHandlers\\DynaCopy",
    };
    for (const wchar_t* handler : handlers) {
        reg_set(root, handler, L"", clsid);
    }
    (void)system;
}

void unregister_handlers(HKEY root) {
    const std::wstring clsid = L"{7A3B2D4E-9C61-4F1D-9B4E-D1A5C2E8F301}";
    const wchar_t* handlers[] = {
        L"Software\\Classes\\*\\shellex\\ContextMenuHandlers\\DynaCopy",
        L"Software\\Classes\\Directory\\shellex\\ContextMenuHandlers\\DynaCopy",
        L"Software\\Classes\\Directory\\Background\\shellex\\ContextMenuHandlers\\DynaCopy",
        L"Software\\Classes\\Folder\\shellex\\ContextMenuHandlers\\DynaCopy",
        L"Software\\Classes\\Directory\\shellex\\DragDropHandlers\\DynaCopy",
        L"Software\\Classes\\Folder\\shellex\\DragDropHandlers\\DynaCopy",
    };
    for (const wchar_t* handler : handlers) {
        ::SHDeleteKeyW(root, handler);
    }
    ::SHDeleteKeyW(root, (L"Software\\Classes\\CLSID\\" + clsid).c_str());
}

}  // namespace

extern "C" __declspec(dllexport) HRESULT STDAPICALLTYPE
DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv) {
    if (ppv == nullptr) {
        return E_POINTER;
    }
    if (!IsEqualCLSID(clsid, kClsid)) {
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    static DynaCopyClassFactory factory;
    return factory.QueryInterface(riid, ppv);
}

extern "C" __declspec(dllexport) HRESULT STDAPICALLTYPE DllCanUnloadNow() {
    return g_object_count == 0 ? S_OK : S_FALSE;
}

extern "C" __declspec(dllexport) HRESULT STDAPICALLTYPE
DynaCopyRegisterServer(BOOL system_wide) {
    register_handlers(system_wide ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER,
                      system_wide != FALSE);
    ::SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}

extern "C" __declspec(dllexport) HRESULT STDAPICALLTYPE
DynaCopyUnregisterServer(BOOL system_wide) {
    unregister_handlers(system_wide ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER);
    ::SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}

extern "C" __declspec(dllexport) HRESULT STDAPICALLTYPE DllRegisterServer() {
    return DynaCopyRegisterServer(FALSE);
}

extern "C" __declspec(dllexport) HRESULT STDAPICALLTYPE DllUnregisterServer() {
    return DynaCopyUnregisterServer(FALSE);
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        ::DisableThreadLibraryCalls(module);
    }
    return TRUE;
}
