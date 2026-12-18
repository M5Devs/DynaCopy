// DynaCopy - persistent configuration implementation.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dynacopy/config.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>

#include "dynacopy/platform.h"

namespace dynacopy {
namespace {

std::string trim(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
        ++begin;
    }
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
        --end;
    }
    return text.substr(begin, end - begin);
}

std::string lowercase(std::string text) {
    for (char& ch : text) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

bool parse_bool(const std::string& text, bool& out) {
    const std::string value = lowercase(trim(text));
    if (value == "1" || value == "true" || value == "yes" || value == "on") {
        out = true;
        return true;
    }
    if (value == "0" || value == "false" || value == "no" || value == "off") {
        out = false;
        return true;
    }
    return false;
}

bool parse_uint64(const std::string& text, std::uint64_t& out) {
    const std::string value = trim(text);
    if (value.empty()) {
        return false;
    }
    std::uint64_t result = 0;
    for (char ch : value) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        const std::uint64_t digit = static_cast<std::uint64_t>(ch - '0');
        if (result > (UINT64_MAX - digit) / 10) {
            return false;
        }
        result = result * 10 + digit;
    }
    out = result;
    return true;
}

std::string env_or_empty(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
}

std::string join_path(const std::string& base, const std::string& child) {
    if (base.empty()) {
        return child;
    }
    return pal::path_join(base, child);
}

}  // namespace

bool parse_hardware_profile(const std::string& text, HardwareProfile& out) {
    const std::string value = lowercase(trim(text));
    if (value == "legacy_hdd" || value == "legacy" || value == "hdd" ||
        value == "legacy-hdd") {
        out = HardwareProfile::LegacyHDD;
        return true;
    }
    if (value == "balanced_ssd" || value == "balanced" || value == "ssd" ||
        value == "balanced-ssd") {
        out = HardwareProfile::BalancedSSD;
        return true;
    }
    if (value == "nvme_beast" || value == "nvme" || value == "beast" ||
        value == "nvme-beast") {
        out = HardwareProfile::NVMeBeast;
        return true;
    }
    if (value == "custom") {
        out = HardwareProfile::Custom;
        return true;
    }
    return false;
}

ProfileDefaults profile_defaults(HardwareProfile profile) {
    switch (profile) {
        case HardwareProfile::LegacyHDD:
            // Two streams keep older mechanical disks from thrashing; a deep
            // buffer queue hides seek latency without flooding the cache.
            return ProfileDefaults{2, 1u << 20, 16};
        case HardwareProfile::BalancedSSD:
            return ProfileDefaults{6, 1u << 20, 8};
        case HardwareProfile::NVMeBeast:
            return ProfileDefaults{16, 2u << 20, 32};
        case HardwareProfile::Custom:
            break;
    }
    return ProfileDefaults{};
}

void apply_profile(Config& config, HardwareProfile profile) {
    config.profile = profile;
    const ProfileDefaults defaults = profile_defaults(profile);
    if (profile == HardwareProfile::Custom) {
        return;
    }
    config.threads = defaults.threads;
}

bool parse_rate_kbps(const std::string& text, std::uint64_t& out) {
    std::string value = lowercase(trim(text));
    if (value.empty()) {
        return false;
    }
    std::uint64_t multiplier = 1;
    auto strip_suffix = [&value](const char* suffix) -> bool {
        const std::string s(suffix);
        if (value.size() >= s.size() &&
            value.compare(value.size() - s.size(), s.size(), s) == 0) {
            value.erase(value.size() - s.size());
            return true;
        }
        return false;
    };
    if (strip_suffix("kib") || strip_suffix("kb") || strip_suffix("k")) {
        multiplier = 1;
    } else if (strip_suffix("mib") || strip_suffix("mb") || strip_suffix("m")) {
        multiplier = 1024;
    } else if (strip_suffix("gib") || strip_suffix("gb") || strip_suffix("g")) {
        multiplier = 1024 * 1024;
    }
    value = trim(value);
    std::uint64_t number = 0;
    if (!parse_uint64(value, number)) {
        return false;
    }
    if (number > UINT64_MAX / multiplier) {
        return false;
    }
    out = number * multiplier;
    return true;
}

std::string config_directory() {
#if defined(_WIN32)
    std::string appdata = env_or_empty("APPDATA");
    if (appdata.empty()) {
        const std::string profile = env_or_empty("USERPROFILE");
        if (!profile.empty()) {
            appdata = join_path(profile, "AppData\\Roaming");
        }
    }
    return join_path(appdata, "DynaCopy");
#else
    const std::string xdg = env_or_empty("XDG_CONFIG_HOME");
    if (!xdg.empty()) {
        return join_path(xdg, "dynacopy");
    }
    const std::string home = env_or_empty("HOME");
    if (!home.empty()) {
        return join_path(home, ".config/dynacopy");
    }
    return std::string();
#endif
}

std::string default_config_path() {
    const std::string override_path = env_or_empty("DYNACOPY_CONFIG");
    if (!override_path.empty()) {
        return override_path;
    }
    const std::string directory = config_directory();
    if (directory.empty()) {
        return std::string();
    }
    return join_path(directory, "dynacopy.ini");
}

std::string serialize_config(const Config& config) {
    std::string out;
    out += "; DynaCopy user defaults. Generated by dynacopy / dynacopy-gui.\n";
    out += "[general]\n";
    out += "profile=" + std::string(to_string(config.profile)) + "\n";
    out += "threads=" + std::to_string(config.threads) + "\n";
    out += std::string("verify=") + (config.verify ? "true" : "false") + "\n";
    out += std::string("preserve_timestamps=") +
           (config.preserve_timestamps ? "true" : "false") + "\n";
    out += "collision=" + std::string(to_string(config.collision)) + "\n";
    out += "speed_limit_kbps=" + std::to_string(config.speed_limit_kbps) + "\n";
    out += std::string("skip_space_check=") +
           (config.skip_space_check ? "true" : "false") + "\n";
    out += "\n[integration]\n";
    out += std::string("enabled=") + (config.integration_enabled ? "true" : "false") +
           "\n";
    out += std::string("intercept_paste=") +
           (config.intercept_paste ? "true" : "false") + "\n";
    return out;
}

bool parse_config(const std::string& text, Config& out, std::string* error) {
    bool ok = true;
    bool have_profile = false;
    HardwareProfile parsed_profile = out.profile;
    bool have_threads = false;
    unsigned parsed_threads = out.threads;
    std::string section;
    std::size_t line_start = 0;
    while (line_start <= text.size()) {
        std::size_t line_end = text.find('\n', line_start);
        if (line_end == std::string::npos) {
            line_end = text.size();
        }
        std::string line = text.substr(line_start, line_end - line_start);
        line_start = line_end + 1;

        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        line = trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') {
            continue;
        }
        if (line.front() == '[' && line.back() == ']') {
            section = lowercase(trim(line.substr(1, line.size() - 2)));
            continue;
        }
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos) {
            continue;
        }
        const std::string key = lowercase(trim(line.substr(0, equals)));
        const std::string value = trim(line.substr(equals + 1));
        if (key.empty()) {
            continue;
        }

        bool handled = true;
        if (key == "profile" || key == "hardware_profile") {
            HardwareProfile profile = parsed_profile;
            if (parse_hardware_profile(value, profile)) {
                parsed_profile = profile;
                have_profile = true;
            } else {
                handled = false;
            }
        } else if (key == "threads") {
            std::uint64_t number = 0;
            if (parse_uint64(value, number) && number <= 4096) {
                parsed_threads = static_cast<unsigned>(number);
                have_threads = true;
            } else {
                handled = false;
            }
        } else if (key == "verify") {
            handled = parse_bool(value, out.verify);
        } else if (key == "preserve_timestamps" || key == "preserve_times") {
            handled = parse_bool(value, out.preserve_timestamps);
        } else if (key == "collision" || key == "collision_policy") {
            CollisionPolicy policy = out.collision;
            if (parse_collision_policy(value, policy)) {
                out.collision = policy;
            } else {
                handled = false;
            }
        } else if (key == "speed_limit_kbps" || key == "speed_limit") {
            std::uint64_t rate = 0;
            if (parse_rate_kbps(value, rate)) {
                out.speed_limit_kbps = rate;
            } else {
                handled = false;
            }
        } else if (key == "skip_space_check") {
            handled = parse_bool(value, out.skip_space_check);
        } else if (key == "integration_enabled" || key == "integration" ||
                   (key == "enabled" && section == "integration")) {
            handled = parse_bool(value, out.integration_enabled);
        } else if (key == "intercept_paste") {
            handled = parse_bool(value, out.intercept_paste);
        } else {
            continue;  // Unknown keys are tolerated for forward compatibility.
        }

        if (!handled) {
            ok = false;
            if (error != nullptr) {
                *error += "invalid value for '" + key + "': " + value + "\n";
            }
        }
    }
    // Apply the profile before an explicit thread count so key order in the
    // file never matters.
    if (have_profile) {
        apply_profile(out, parsed_profile);
    }
    if (have_threads) {
        out.threads = parsed_threads;
    }
    return ok;
}

bool load_config_file(const std::string& path, Config& out, std::string* error) {
    if (path.empty()) {
        return false;
    }
    Error open_err;
    pal::FileHandle handle = pal::open_file(path, pal::OpenMode::Read, open_err);
    if (!handle.valid()) {
        return false;
    }
    std::string text;
    std::vector<char> buffer(16 * 1024);
    for (;;) {
        Error read_err;
        const std::int64_t got = handle.read(buffer.data(), buffer.size(), read_err);
        if (got < 0) {
            return false;
        }
        if (got == 0) {
            break;
        }
        text.append(buffer.data(), static_cast<std::size_t>(got));
    }
    return parse_config(text, out, error);
}

bool save_config_file(const std::string& path, const Config& config) {
    if (path.empty()) {
        return false;
    }
    const std::string parent = pal::path_parent(path);
    if (!parent.empty() && parent != path && !pal::path_exists(parent)) {
        Error mkdir_err;
        if (!pal::create_directories(parent, mkdir_err)) {
            return false;
        }
    }
    Error open_err;
    pal::FileHandle handle =
        pal::open_file(path, pal::OpenMode::WriteCreateTruncate, open_err);
    if (!handle.valid()) {
        return false;
    }
    const std::string text = serialize_config(config);
    std::size_t offset = 0;
    while (offset < text.size()) {
        Error write_err;
        const std::int64_t put =
            handle.write(text.data() + offset, text.size() - offset, write_err);
        if (put <= 0) {
            return false;
        }
        offset += static_cast<std::size_t>(put);
    }
    Error flush_err;
    handle.flush(flush_err);
    return true;
}

bool load_default_config(Config& out, std::string* error) {
    return load_config_file(default_config_path(), out, error);
}

bool save_default_config(const Config& config) {
    return save_config_file(default_config_path(), config);
}

}  // namespace dynacopy
