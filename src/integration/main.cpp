// DynaCopy - cross-platform shell integration manager.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Usage:
//   dynacopy-integrate install [--make-default] [--system]
//                              [--intercept-paste] [--shell-aliases]
//   dynacopy-integrate uninstall [--system]
//   dynacopy-integrate status [--system]
//   dynacopy-integrate shell-aliases

#include "dynacopy/dynacopy.h"
#include "dynacopy/integration.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

const char* kProgram = "dynacopy-integrate";

void print_usage(std::FILE* out) {
    std::fprintf(
        out,
        "DynaCopy %s shell integration manager\n\n"
        "Usage: %s <install|uninstall|status|shell-aliases> [options]\n\n"
        "Commands:\n"
        "  install          Install file-manager integration for the current user\n"
        "  uninstall        Remove generated files and registry keys\n"
        "  status           Show installed/missing integration pieces\n"
        "  shell-aliases    Print optional dcp/dmv shell functions\n\n"
        "Options:\n"
        "  --make-default   Prefer DynaCopy in shell menus (where supported)\n"
        "  --system         Register machine-wide (HKLM / /usr/local; needs admin)\n"
        "  --intercept-paste Install the opt-in Ctrl+V clipboard agent\n"
        "  --shell-aliases  Also install the dcp/dmv helper file\n"
        "  -h, --help       Show this help\n"
        "  -V, --version    Show version\n",
        DYNACOPY_VERSION_STRING, kProgram);
}

std::string directory_of(const char* path) {
    if (path == nullptr) {
        return std::string();
    }
    const std::string value(path);
    const std::size_t slash = value.find_last_of("/\\");
    return slash == std::string::npos ? std::string() : value.substr(0, slash);
}

}  // namespace

int main(int argc, char** argv) {
    std::string command;
    dynacopy::integration::Options options;
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (arg == nullptr) {
            continue;
        }
        if (std::strcmp(arg, "-h") == 0 || std::strcmp(arg, "--help") == 0) {
            print_usage(stdout);
            return 0;
        }
        if (std::strcmp(arg, "-V") == 0 || std::strcmp(arg, "--version") == 0) {
            std::printf("DynaCopy integration manager %s\n", DYNACOPY_VERSION_STRING);
            return 0;
        }
        if (std::strcmp(arg, "--make-default") == 0) {
            options.make_default = true;
        } else if (std::strcmp(arg, "--system") == 0) {
            options.system = true;
        } else if (std::strcmp(arg, "--intercept-paste") == 0) {
            options.intercept_paste = true;
        } else if (std::strcmp(arg, "--shell-aliases") == 0) {
            options.shell_aliases = true;
        } else if (arg[0] == '-') {
            std::fprintf(stderr, "%s: unknown option %s\n", kProgram, arg);
            print_usage(stderr);
            return 2;
        } else if (command.empty()) {
            command = arg;
        } else {
            std::fprintf(stderr, "%s: unexpected argument %s\n", kProgram, arg);
            return 2;
        }
    }

    if (command.empty()) {
        command = "status";
    }
    if (command == "shell-aliases") {
        std::fputs(dynacopy::integration::shell_aliases_text().c_str(), stdout);
        return 0;
    }
    if (command != "install" && command != "uninstall" && command != "status") {
        std::fprintf(stderr, "%s: unknown command %s\n", kProgram, command.c_str());
        print_usage(stderr);
        return 2;
    }

    dynacopy::integration::Environment environment =
        dynacopy::integration::default_environment();
    const std::string app_dir = directory_of(argc > 0 ? argv[0] : nullptr);
    if (!app_dir.empty()) {
        environment.app_dir = dynacopy::pal::absolute_path(app_dir);
    }

    if (command == "install") {
        const dynacopy::integration::Result result =
            dynacopy::integration::install(environment, options);
        for (const std::string& message : result.messages) {
            std::printf("%s\n", message.c_str());
        }
        for (const std::string& path : result.paths) {
            std::printf("  %s\n", path.c_str());
        }
        for (const std::string& error : result.errors) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
        }
        return result.ok ? 0 : 1;
    }

    if (command == "uninstall") {
        const dynacopy::integration::Result result =
            dynacopy::integration::uninstall(environment, options);
        for (const std::string& message : result.messages) {
            std::printf("%s\n", message.c_str());
        }
        for (const std::string& path : result.paths) {
            std::printf("  removed %s\n", path.c_str());
        }
        for (const std::string& error : result.errors) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
        }
        return result.ok ? 0 : 1;
    }

    const dynacopy::integration::Status status =
        dynacopy::integration::status(environment, options);
    for (const std::string& detail : status.details) {
        std::printf("%s\n", detail.c_str());
    }
    for (const std::string& path : status.present) {
        std::printf("  present: %s\n", path.c_str());
    }
    for (const std::string& path : status.missing) {
        std::printf("  missing: %s\n", path.c_str());
    }
    if (options.shell_aliases) {
        std::printf("\n%s", dynacopy::integration::shell_aliases_text().c_str());
    }
    return 0;
}
