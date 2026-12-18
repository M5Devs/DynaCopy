// DynaCopy - start/stop the optional clipboard paste agent from the GUI.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "integration_agent.h"

#include "dynacopy/platform.h"

#if defined(_WIN32)
#include <windows.h>

#include <vector>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <thread>
#endif

namespace dynacopy {
namespace gui {

namespace {

std::string agent_path(const std::string& app_dir, const char* name) {
    if (app_dir.empty()) {
        return name;
    }
    return dynacopy::pal::path_join(app_dir, name);
}

}  // namespace

IntegrationAgent::~IntegrationAgent() { stop(); }

#if defined(_WIN32)

namespace {

std::wstring widen(const std::string& text) {
    if (text.empty()) {
        return std::wstring();
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (size <= 0) {
        return std::wstring();
    }
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), size);
    wide.resize(static_cast<std::size_t>(size - 1));
    return wide;
}

}  // namespace

bool IntegrationAgent::start(const std::string& app_dir, std::string& error) {
    stop();
    std::string exe = agent_path(app_dir, "dynacopy-agent.exe");
    if (app_dir.empty() || !dynacopy::pal::path_exists(exe)) {
        exe = "dynacopy-agent.exe";
    }
    std::wstring command = L"\"" + widen(exe) + L"\" --watch";
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(widen(exe).c_str(), mutable_command.data(), nullptr, nullptr,
                        FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                        &process)) {
        error = "could not start dynacopy-agent (error " +
                std::to_string(GetLastError()) + ")";
        return false;
    }
    CloseHandle(process.hThread);
    process_ = process.hProcess;
    return true;
}

void IntegrationAgent::stop() {
    if (process_ == nullptr) {
        return;
    }
    HANDLE handle = static_cast<HANDLE>(process_);
    TerminateProcess(handle, 0);
    WaitForSingleObject(handle, 2000);
    CloseHandle(handle);
    process_ = nullptr;
}

bool IntegrationAgent::running() const {
    if (process_ == nullptr) {
        return false;
    }
    return WaitForSingleObject(static_cast<HANDLE>(process_), 0) == WAIT_TIMEOUT;
}

#else

bool IntegrationAgent::start(const std::string& app_dir, std::string& error) {
    stop();
    const std::string exe = agent_path(app_dir, "dynacopy-agent");
    const bool have_exe = dynacopy::pal::path_exists(exe);
    const pid_t pid = ::fork();
    if (pid < 0) {
        error = "fork failed";
        return false;
    }
    if (pid == 0) {
        ::setsid();
        const int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            ::dup2(devnull, STDOUT_FILENO);
            ::dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) {
                ::close(devnull);
            }
        }
        if (have_exe) {
            ::execl(exe.c_str(), exe.c_str(), "--watch",
                    static_cast<char*>(nullptr));
        } else {
            ::execlp("dynacopy-agent", "dynacopy-agent", "--watch",
                     static_cast<char*>(nullptr));
        }
        ::_exit(127);
    }
    // Reap an exec failure (127) immediately so the toggle can report it.
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    int status = 0;
    if (::waitpid(pid, &status, WNOHANG) == pid) {
        error = "dynacopy-agent failed to start";
        return false;
    }
    pid_ = pid;
    return true;
}

void IntegrationAgent::stop() {
    if (pid_ <= 0) {
        return;
    }
    const pid_t pid = static_cast<pid_t>(pid_);
    ::kill(pid, SIGTERM);
    ::waitpid(pid, nullptr, 0);
    pid_ = 0;
}

bool IntegrationAgent::running() const {
    if (pid_ <= 0) {
        return false;
    }
    return ::kill(static_cast<pid_t>(pid_), 0) == 0;
}

#endif

}  // namespace gui
}  // namespace dynacopy
