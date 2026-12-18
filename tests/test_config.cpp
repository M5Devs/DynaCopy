// DynaCopy - M7 configuration, hardware profile and rate parsing tests.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdint>
#include <cstdlib>
#include <string>

#include "dynacopy/config.h"
#include "dynacopy/platform.h"
#include "test_support.h"

namespace {

#if defined(_WIN32)
void set_env(const char* name, const char* value) { ::_putenv_s(name, value); }
void unset_env(const char* name) { ::_putenv_s(name, ""); }
#else
void set_env(const char* name, const char* value) { ::setenv(name, value, 1); }
void unset_env(const char* name) { ::unsetenv(name); }
#endif

bool same_config(const dynacopy::Config& a, const dynacopy::Config& b) {
    return a.profile == b.profile && a.threads == b.threads && a.verify == b.verify &&
           a.preserve_timestamps == b.preserve_timestamps &&
           a.collision == b.collision &&
           a.speed_limit_kbps == b.speed_limit_kbps &&
           a.skip_space_check == b.skip_space_check &&
           a.integration_enabled == b.integration_enabled &&
           a.intercept_paste == b.intercept_paste;
}

}  // namespace

int main() {
    TEST_BEGIN("test_config");

    // --- Hardware profiles -------------------------------------------------
    dynacopy::HardwareProfile profile = dynacopy::HardwareProfile::Custom;
    CHECK(dynacopy::parse_hardware_profile("legacy_hdd", profile));
    CHECK(profile == dynacopy::HardwareProfile::LegacyHDD);
    CHECK(dynacopy::parse_hardware_profile("ssd", profile));
    CHECK(profile == dynacopy::HardwareProfile::BalancedSSD);
    CHECK(dynacopy::parse_hardware_profile("NVMe", profile));
    CHECK(profile == dynacopy::HardwareProfile::NVMeBeast);
    CHECK(dynacopy::parse_hardware_profile("custom", profile));
    CHECK(profile == dynacopy::HardwareProfile::Custom);
    CHECK(!dynacopy::parse_hardware_profile("quantum", profile));

    const dynacopy::ProfileDefaults hdd =
        dynacopy::profile_defaults(dynacopy::HardwareProfile::LegacyHDD);
    const dynacopy::ProfileDefaults ssd =
        dynacopy::profile_defaults(dynacopy::HardwareProfile::BalancedSSD);
    const dynacopy::ProfileDefaults nvme =
        dynacopy::profile_defaults(dynacopy::HardwareProfile::NVMeBeast);
    CHECK_EQ(hdd.threads, 2);
    CHECK(hdd.buffer_count >= 8);
    CHECK(ssd.threads >= 4 && ssd.threads <= 8);
    CHECK_EQ(nvme.threads, 16);
    CHECK(nvme.threads > ssd.threads);

    dynacopy::Config config;
    config.threads = 3;
    dynacopy::apply_profile(config, dynacopy::HardwareProfile::LegacyHDD);
    CHECK(config.profile == dynacopy::HardwareProfile::LegacyHDD);
    CHECK_EQ(config.threads, 2);
    config.threads = 7;
    dynacopy::apply_profile(config, dynacopy::HardwareProfile::Custom);
    CHECK(config.profile == dynacopy::HardwareProfile::Custom);
    CHECK_EQ(config.threads, 7);

    // --- Rate parsing ------------------------------------------------------
    std::uint64_t rate = 12345;
    CHECK(dynacopy::parse_rate_kbps("0", rate));
    CHECK_EQ(rate, 0);
    CHECK(dynacopy::parse_rate_kbps("500", rate));
    CHECK_EQ(rate, 500);
    CHECK(dynacopy::parse_rate_kbps("500K", rate));
    CHECK_EQ(rate, 500);
    CHECK(dynacopy::parse_rate_kbps("10M", rate));
    CHECK_EQ(rate, 10 * 1024);
    CHECK(dynacopy::parse_rate_kbps("2mib", rate));
    CHECK_EQ(rate, 2 * 1024);
    CHECK(dynacopy::parse_rate_kbps("1G", rate));
    CHECK_EQ(rate, 1024 * 1024);
    CHECK(!dynacopy::parse_rate_kbps("", rate));
    CHECK(!dynacopy::parse_rate_kbps("fast", rate));
    CHECK(!dynacopy::parse_rate_kbps("10X", rate));

    dynacopy::CollisionPolicy policy = dynacopy::CollisionPolicy::Ask;
    CHECK(dynacopy::parse_collision_policy("newer", policy));
    CHECK(policy == dynacopy::CollisionPolicy::OverwriteIfNewer);
    CHECK(dynacopy::parse_collision_policy("RENAME", policy));
    CHECK(policy == dynacopy::CollisionPolicy::Rename);
    CHECK(!dynacopy::parse_collision_policy("explode", policy));

    // --- INI round trip ----------------------------------------------------
    dynacopy::Config original;
    original.profile = dynacopy::HardwareProfile::NVMeBeast;
    original.threads = 12;
    original.verify = true;
    original.preserve_timestamps = false;
    original.collision = dynacopy::CollisionPolicy::Rename;
    original.speed_limit_kbps = 4096;
    original.skip_space_check = true;
    original.integration_enabled = true;
    original.intercept_paste = true;

    const std::string text = dynacopy::serialize_config(original);
    dynacopy::Config parsed;
    std::string error;
    CHECK(dynacopy::parse_config(text, parsed, &error));
    CHECK(error.empty());
    CHECK(same_config(original, parsed));
    // Serialising the parsed form is stable.
    CHECK_STR(dynacopy::serialize_config(parsed), text);

    // Key order never changes the outcome: an explicit thread count wins over
    // the profile default even when it appears first.
    dynacopy::Config ordered;
    CHECK(dynacopy::parse_config(
        "threads=9\nprofile=legacy_hdd\nspeed_limit=2M\nverify=yes\n", ordered,
        &error));
    CHECK(ordered.profile == dynacopy::HardwareProfile::LegacyHDD);
    CHECK_EQ(ordered.threads, 9);
    CHECK_EQ(ordered.speed_limit_kbps, 2048);
    CHECK(ordered.verify);

    // Comments, sections and unknown keys are tolerated.
    dynacopy::Config tolerant;
    CHECK(dynacopy::parse_config(
        "; comment\n# another\n[general]\nunknown_key=whatever\n\n"
        "preserve_times=off\n",
        tolerant, &error));
    CHECK(!tolerant.preserve_timestamps);

    // A malformed value reports an error but does not discard valid keys.
    dynacopy::Config partial;
    partial.verify = false;
    error.clear();
    CHECK(!dynacopy::parse_config("verify=true\nthreads=oops\n", partial, &error));
    CHECK(!error.empty());
    CHECK(partial.verify);

    // --- File round trip ---------------------------------------------------
    const std::string root = dctest::make_temp_dir("config");
    REQUIRE(!root.empty());
    const std::string nested =
        dynacopy::pal::path_join(root, "deep/dynacopy.ini");
    CHECK(dynacopy::save_config_file(nested, original));
    CHECK(dynacopy::pal::path_exists(nested));
    dynacopy::Config loaded;
    CHECK(dynacopy::load_config_file(nested, loaded));
    CHECK(same_config(original, loaded));

    dynacopy::Config missing;
    missing.threads = 42;
    CHECK(!dynacopy::load_config_file(dynacopy::pal::path_join(root, "nope.ini"),
                                      missing));
    CHECK_EQ(missing.threads, 42);

    // --- default_config_path honours DYNACOPY_CONFIG -----------------------
    const std::string override_path = dynacopy::pal::path_join(root, "override.ini");
    set_env("DYNACOPY_CONFIG", override_path.c_str());
    CHECK_STR(dynacopy::default_config_path(), override_path);
    CHECK(dynacopy::save_default_config(original));
    dynacopy::Config via_default;
    CHECK(dynacopy::load_default_config(via_default));
    CHECK(same_config(original, via_default));
    unset_env("DYNACOPY_CONFIG");

    dctest::remove_tree(root);
    TEST_END("test_config");
}
