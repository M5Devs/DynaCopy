// DynaCopy - cross-platform file-manager integration manager.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// This module generates/removes the user-local integration files and registry
// entries used by file managers. It deliberately does not use std::filesystem;
// directory creation and removal go through the native PAL.

#ifndef DYNACOPY_INTEGRATION_H
#define DYNACOPY_INTEGRATION_H

#include <string>
#include <vector>

namespace dynacopy {
namespace integration {

/// Inputs that make the installer testable without touching the real user
/// profile. Empty fields are filled from HOME / XDG_* / USERPROFILE.
struct Environment {
    std::string home;
    std::string xdg_data_home;
    std::string xdg_config_home;
    /// Directory containing dynacopy-gui / dynacopy-agent. Empty means use
    /// the executable names from PATH in generated launchers.
    std::string app_dir;
};

Environment default_environment();

struct Options {
    bool system = false;
    bool make_default = false;
    bool intercept_paste = false;
    bool shell_aliases = false;
};

struct Result {
    bool ok = true;
    std::vector<std::string> paths;
    std::vector<std::string> messages;
    std::vector<std::string> errors;
};

struct Status {
    bool installed = false;
    std::vector<std::string> present;
    std::vector<std::string> missing;
    std::vector<std::string> details;
};

/// Installs per-user integration. @p result.paths lists generated files or
/// registry keys. On POSIX this creates KDE/Dolphin service menus, Nautilus,
/// Nemo and Caja scripts, a Thunar custom-action snippet, optional agent
/// autostart and optional shell aliases.
Result install(const Environment& environment, const Options& options);

/// Removes everything recorded by install(), including the manifest, and
/// prunes empty integration directories. Unknown files are never touched.
Result uninstall(const Environment& environment, const Options& options);

/// Reports which known integration pieces are present.
Status status(const Environment& environment, const Options& options);

/// Returns the safe interactive shell helper text (`dcp` / `dmv`).
std::string shell_aliases_text();

}  // namespace integration
}  // namespace dynacopy

#endif  // DYNACOPY_INTEGRATION_H
