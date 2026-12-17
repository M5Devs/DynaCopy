// DynaCopy - small cross-platform process launcher.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "launcher.h"

#include <cstdlib>
#include <string>
#include <vector>

#include "dynacopy/platform.h"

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
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace dynacopy {
namespace integration {
namespace launcher {
namespace {

#if !defined(_WIN32)
std::string quote_posix(const std::string& value) {
    std::string out = "'";
    for (char ch : value) {
        if (ch == '\'') {
            out += "'\\''";
        } else {
            out += ch;
        }
    }
    out += "'";
    return out;
}
#endif

#if defined(_WIN32)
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

std::wstring quote_windows(const std::wstring& value) {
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
#endif

}  // namespace

std::string executable_directory(const char* argv0) {
    if (argv0 == nullptr) {
        return std::string();
    }
    const std::string path(argv0);
    const std::string parent = pal::path_parent(path);
    if (parent.empty() || parent == path) {
        return std::string();
    }
    return parent;
}

bool launch(const std::string& executable, const std::vector<std::string>& args,
            std::string& error) {
    error.clear();
#if defined(_WIN32)
    std::wstring command = quote_windows(widen(executable));
    for (const std::string& arg : args) {
        command += L" ";
        command += quote_windows(widen(arg));
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    std::wstring mutable_command = command;
    if (::CreateProcessW(nullptr, &mutable_command[0], nullptr, nullptr, FALSE,
                         CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &startup,
                         &process) == 0) {
        error = "CreateProcessW failed";
        return false;
    }
    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);
    return true;
#else
    std::string command = quote_posix(executable);
    for (const std::string& arg : args) {
        command += " ";
        command += quote_posix(arg);
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
        error = "fork failed";
        return false;
    }
    if (pid == 0) {
        ::setsid();
        ::execl("/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
        ::_exit(127);
    }
    return true;
#endif
}

bool launch_gui(const std::string& app_dir, const std::vector<std::string>& sources,
                const std::string& destination, bool move, std::string& error) {
    if (sources.empty()) {
        error = "no sources supplied";
        return false;
    }
    const std::string executable =
        app_dir.empty() ? "dynacopy-gui" : pal::path_join(app_dir, "dynacopy-gui");
    std::vector<std::string> args;
    args.push_back("--mode");
    args.push_back(move ? "move" : "copy");
    args.push_back("--auto-start");
    args.push_back("--src");
    for (const std::string& source : sources) {
        args.push_back(source);
    }
    args.push_back("--dst");
    args.push_back(destination);
    return launch(executable, args, error);
}

}  // namespace launcher
}  // namespace integration
}  // namespace dynacopy
