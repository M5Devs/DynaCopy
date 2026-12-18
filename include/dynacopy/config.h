// DynaCopy - persistent configuration and hardware profiles.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A zero-dependency INI/key-value store for user defaults. The file lives at
//   POSIX : $XDG_CONFIG_HOME/dynacopy/dynacopy.ini
//           (falling back to ~/.config/dynacopy/dynacopy.ini)
//   Win32 : %APPDATA%\DynaCopy\dynacopy.ini
// Set DYNACOPY_CONFIG to override the path (used by tests and embedders).
//
// Hardware profiles map a machine class onto engine defaults. "Custom" keeps
// whatever the user configured; the named profiles overwrite thread and buffer
// defaults while leaving user preferences (verify, collision, speed limit)
// untouched.

#ifndef DYNACOPY_CONFIG_H
#define DYNACOPY_CONFIG_H

#include <cstddef>
#include <cstdint>
#include <string>

#include "dynacopy/collision.h"

namespace dynacopy {

enum class HardwareProfile {
    LegacyHDD,
    BalancedSSD,
    NVMeBeast,
    Custom
};

inline const char* to_string(HardwareProfile profile) {
    switch (profile) {
        case HardwareProfile::LegacyHDD:   return "legacy_hdd";
        case HardwareProfile::BalancedSSD: return "balanced_ssd";
        case HardwareProfile::NVMeBeast:   return "nvme_beast";
        case HardwareProfile::Custom:      return "custom";
    }
    return "custom";
}

/// Human-readable label for the GUI/profile picker.
inline const char* profile_label(HardwareProfile profile) {
    switch (profile) {
        case HardwareProfile::LegacyHDD:   return "Legacy HDD";
        case HardwareProfile::BalancedSSD: return "Balanced SSD";
        case HardwareProfile::NVMeBeast:   return "NVMe";
        case HardwareProfile::Custom:      return "Custom";
    }
    return "Custom";
}

bool parse_hardware_profile(const std::string& text, HardwareProfile& out);

/// Engine defaults for a profile. Custom reports zeroes: it imposes nothing.
struct ProfileDefaults {
    unsigned threads = 0;
    std::size_t buffer_size = 0;
    std::size_t buffer_count = 0;
};

ProfileDefaults profile_defaults(HardwareProfile profile);

struct Config {
    HardwareProfile profile = HardwareProfile::BalancedSSD;
    /// 0 selects the profile's thread count (and, for Custom, the engine's).
    unsigned threads = 0;
    bool verify = false;
    bool preserve_timestamps = true;
    CollisionPolicy collision = CollisionPolicy::Overwrite;
    /// KiB/s; 0 = unlimited.
    std::uint64_t speed_limit_kbps = 0;
    bool skip_space_check = false;
    /// DynaCopy default OS integration and paste agent enabled.
    bool integration_enabled = false;
    bool intercept_paste = false;
};

/// Applies a profile's engine defaults to @p config. Custom is a no-op.
void apply_profile(Config& config, HardwareProfile profile);

/// Parses a rate such as "0", "500K", "10M", "1G" (KiB/s base) or a plain
/// KiB/s integer. Returns false on malformed input or overflow.
bool parse_rate_kbps(const std::string& text, std::uint64_t& out);

/// Directory holding dynacopy.ini (without creating it).
std::string config_directory();

/// Full path to dynacopy.ini. Honours DYNACOPY_CONFIG.
std::string default_config_path();

/// Serialises to the INI format used on disk. Round-trips through parse_config.
std::string serialize_config(const Config& config);

/// Parses INI text. Unknown keys and sections are ignored; malformed values
/// leave the corresponding field untouched and append to @p error when set.
/// Returns false only when @p error receives a message.
bool parse_config(const std::string& text, Config& out, std::string* error = nullptr);

bool load_config_file(const std::string& path, Config& out,
                      std::string* error = nullptr);
bool save_config_file(const std::string& path, const Config& config);

/// Convenience wrappers around default_config_path(). A missing file is not an
/// error: load returns false and leaves @p out at its defaults.
bool load_default_config(Config& out, std::string* error = nullptr);
bool save_default_config(const Config& config);

}  // namespace dynacopy

#endif  // DYNACOPY_CONFIG_H
