// DynaCopy - POSIX integration installer/uninstaller tests.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <string>

#include "dynacopy/integration.h"
#include "dynacopy/platform.h"
#include "test_support.h"

namespace {

#if !defined(_WIN32)
std::string join(const std::string& root, const std::string& child) {
    return dynacopy::pal::path_join(root, child);
}
#endif

bool contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

}  // namespace

int main() {
    TEST_BEGIN("test_integration_manager");

    CHECK(contains(dynacopy::integration::shell_aliases_text(), "dcp()"));
    CHECK(contains(dynacopy::integration::shell_aliases_text(), "dmv()"));

#if !defined(_WIN32)
    const std::string root = dctest::make_temp_dir("integration");
    REQUIRE(!root.empty());
    dynacopy::integration::Environment environment;
    environment.home = join(root, "home");
    environment.xdg_data_home = join(root, "data");
    environment.xdg_config_home = join(root, "config");
    environment.app_dir = "/opt/dynacopy/bin";

    dynacopy::integration::Options options;
    options.make_default = true;
    options.intercept_paste = true;
    options.shell_aliases = true;
    const dynacopy::integration::Result installed =
        dynacopy::integration::install(environment, options);
    CHECK(installed.ok);
    CHECK(installed.errors.empty());

    const std::string service = join(
        join(environment.xdg_data_home, "kio/servicemenus"), "dynacopy.desktop");
    REQUIRE(dynacopy::pal::path_exists(service));
    const std::string service_text = dctest::read_file(service);
    CHECK(contains(service_text, "Copy with DynaCopy"));
    CHECK(contains(service_text, "Move with DynaCopy"));
    CHECK(contains(service_text, "Paste with DynaCopy"));
    CHECK(contains(service_text, "X-KDE-Ordering=1"));
    CHECK(contains(service_text, "/opt/dynacopy/bin/dynacopy-gui"));

    const std::string nautilus = join(
        join(environment.xdg_data_home, "nautilus/scripts"), "DynaCopy Copy");
    const std::string nemo = join(join(environment.xdg_data_home, "nemo/scripts"),
                                  "DynaCopy Move");
    const std::string caja = join(join(environment.xdg_data_home, "caja/scripts"),
                                  "DynaCopy Paste");
    REQUIRE(dynacopy::pal::path_exists(nautilus));
    REQUIRE(dynacopy::pal::path_exists(nemo));
    REQUIRE(dynacopy::pal::path_exists(caja));
    CHECK(contains(dctest::read_file(nautilus), "--mode copy"));
    CHECK(contains(dctest::read_file(nemo), "--mode move"));

    const std::string thunar =
        join(join(environment.xdg_data_home, "dynacopy"), "thunar-custom-actions.xml");
    const std::string aliases =
        join(join(environment.xdg_data_home, "dynacopy"), "shell-aliases.sh");
#if defined(__APPLE__)
    const std::string agent_launch =
        join(environment.home, "Library/LaunchAgents/com.dynacopy.agent.plist");
#else
    const std::string agent_launch =
        join(join(environment.xdg_config_home, "autostart"), "dynacopy-agent.desktop");
#endif
    REQUIRE(dynacopy::pal::path_exists(thunar));
    REQUIRE(dynacopy::pal::path_exists(aliases));
    REQUIRE(dynacopy::pal::path_exists(agent_launch));
    CHECK(contains(dctest::read_file(thunar), "Copy with DynaCopy"));
    CHECK(contains(dctest::read_file(aliases), "dcp()"));
    CHECK(contains(dctest::read_file(agent_launch), "dynacopy-agent"));

    const dynacopy::integration::Status present =
        dynacopy::integration::status(environment, options);
    CHECK(present.installed);
    CHECK(!present.present.empty());

    const dynacopy::integration::Result removed =
        dynacopy::integration::uninstall(environment, options);
    CHECK(removed.ok);
    CHECK(!dynacopy::pal::path_exists(service));
    CHECK(!dynacopy::pal::path_exists(nautilus));
    CHECK(!dynacopy::pal::path_exists(nemo));
    CHECK(!dynacopy::pal::path_exists(caja));
    CHECK(!dynacopy::pal::path_exists(thunar));
    CHECK(!dynacopy::pal::path_exists(aliases));
    CHECK(!dynacopy::pal::path_exists(agent_launch));
    CHECK(!dynacopy::pal::path_exists(
        join(join(environment.xdg_data_home, "dynacopy"),
             "integration-manifest.txt")));

    const dynacopy::integration::Status empty =
        dynacopy::integration::status(environment, options);
    CHECK(!empty.installed);

    dctest::remove_tree(root);
#endif

    TEST_END("test_integration_manager");
}
