// DynaCopy - small cross-platform process launcher for shell integrations.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DYNACOPY_INTEGRATION_LAUNCHER_H
#define DYNACOPY_INTEGRATION_LAUNCHER_H

#include <string>
#include <vector>

namespace dynacopy {
namespace integration {
namespace launcher {

std::string executable_directory(const char* argv0);

/// Launches dynacopy-gui with --mode/--auto-start/--src/--dst. Returns false
/// and fills @p error when the process could not be started.
bool launch_gui(const std::string& app_dir, const std::vector<std::string>& sources,
                const std::string& destination, bool move, std::string& error);

/// Launches an executable with arguments. Used by the paste helper/agent.
bool launch(const std::string& executable, const std::vector<std::string>& args,
            std::string& error);

}  // namespace launcher
}  // namespace integration
}  // namespace dynacopy

#endif  // DYNACOPY_INTEGRATION_LAUNCHER_H
