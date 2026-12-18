// DynaCopy - start/stop the optional clipboard paste agent from the GUI.
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DYNACOPY_GUI_INTEGRATION_AGENT_H
#define DYNACOPY_GUI_INTEGRATION_AGENT_H

#include <string>

namespace dynacopy {
namespace gui {

/// Owns a single `dynacopy-agent --watch` child process. The agent is started
/// when the user enables the dashboard integration toggle and stopped when it
/// is disabled or the GUI exits.
class IntegrationAgent {
public:
    IntegrationAgent() = default;
    ~IntegrationAgent();

    IntegrationAgent(const IntegrationAgent&) = delete;
    IntegrationAgent& operator=(const IntegrationAgent&) = delete;

    /// Starts the agent from @p app_dir, or from PATH when it is not there.
    bool start(const std::string& app_dir, std::string& error);
    void stop();
    bool running() const;

private:
#if defined(_WIN32)
    void* process_ = nullptr;
#else
    long long pid_ = 0;
#endif
};

}  // namespace gui
}  // namespace dynacopy

#endif  // DYNACOPY_GUI_INTEGRATION_AGENT_H
