// DynaCopy - POSIX/macOS file-manager integration.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dynacopy/integration.h"

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "dynacopy/platform.h"

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace dynacopy {
namespace integration {
namespace {

std::string env_value(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
}

std::string join(const std::string& base, const std::string& child) {
    return pal::path_join(base, child);
}

std::string quote(const std::string& value) {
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

std::string desktop_quote(const std::string& value) {
    std::string out = "\"";
    for (char ch : value) {
        if (ch == '"' || ch == '\\' || ch == '`' || ch == '$') {
            out += '\\';
        }
        out += ch;
    }
    out += "\"";
    return out;
}

#if defined(__APPLE__)
std::string apple_quote(const std::string& value) {
    std::string out = "\"";
    for (char ch : value) {
        if (ch == '\\' || ch == '"') {
            out += '\\';
        }
        out += ch;
    }
    out += "\"";
    return out;
}

std::string xml_escape(const std::string& value) {
    std::string out;
    for (char ch : value) {
        switch (ch) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out += ch; break;
        }
    }
    return out;
}

std::string gui_plain_command(const Environment& env) {
    return env.app_dir.empty() ? "dynacopy-gui"
                               : join(env.app_dir, "dynacopy-gui");
}

#endif

std::string gui_command(const Environment& env) {
    return env.app_dir.empty() ? "dynacopy-gui"
                               : quote(join(env.app_dir, "dynacopy-gui"));
}

std::string paste_command(const Environment& env) {
    if (!env.app_dir.empty()) {
        return quote(join(env.app_dir, "dynacopy-paste"));
    }
    return "dynacopy-paste";
}

std::string gui_desktop_command(const Environment& env) {
    return env.app_dir.empty() ? "dynacopy-gui"
                               : desktop_quote(join(env.app_dir, "dynacopy-gui"));
}

std::string paste_desktop_command(const Environment& env) {
    return env.app_dir.empty() ? "dynacopy-paste"
                               : desktop_quote(join(env.app_dir, "dynacopy-paste"));
}

#if defined(__APPLE__)
std::string agent_plain_command(const Environment& env) {
    return env.app_dir.empty() ? "dynacopy-agent"
                               : join(env.app_dir, "dynacopy-agent");
}

#endif

#if !defined(__APPLE__)
std::string agent_desktop_command(const Environment& env) {
    return env.app_dir.empty() ? "dynacopy-agent"
                               : desktop_quote(join(env.app_dir, "dynacopy-agent"));
}
#endif

std::string data_root(const Environment& env, const Options& options) {
    if (options.system) {
        return "/usr/local/share";
    }
    if (!env.xdg_data_home.empty()) {
        return env.xdg_data_home;
    }
    return join(env.home, ".local/share");
}

std::string config_root(const Environment& env, const Options& options) {
    if (options.system) {
        return "/etc/xdg";
    }
    if (!env.xdg_config_home.empty()) {
        return env.xdg_config_home;
    }
    return join(env.home, ".config");
}

bool write_text(const std::string& path, const std::string& content, Result& result,
                bool executable = false) {
    const std::string parent = pal::path_parent(path);
    if (!parent.empty() && parent != path) {
        Error dir_error;
        if (!pal::create_directories(parent, dir_error)) {
            result.ok = false;
            result.errors.push_back(dir_error.message.empty() ? parent
                                                               : dir_error.message);
            return false;
        }
    }
    std::ofstream stream(path.c_str(), std::ios::binary | std::ios::trunc);
    if (!stream) {
        result.ok = false;
        result.errors.push_back("cannot write " + path);
        return false;
    }
    stream.write(content.data(), static_cast<std::streamsize>(content.size()));
    stream.close();
    if (!stream) {
        result.ok = false;
        result.errors.push_back("cannot write " + path);
        return false;
    }
#if !defined(_WIN32)
    if (executable) {
        ::chmod(path.c_str(), 0755);
    }
#endif
    result.paths.push_back(path);
    return true;
}

bool remove_path(const std::string& path, Result& result) {
    if (!pal::path_exists(path)) {
        return false;
    }
    DirEntry info;
    Error info_error;
    if (pal::get_file_info(path, info, info_error) && info.type == FileType::Directory) {
        Error dir_error;
        if (!pal::remove_directory(path, dir_error)) {
            result.ok = false;
            result.errors.push_back(dir_error.message.empty() ? path
                                                               : dir_error.message);
            return false;
        }
    } else {
        Error file_error;
        if (!pal::remove_file(path, file_error)) {
            result.ok = false;
            result.errors.push_back(file_error.message.empty() ? path
                                                                : file_error.message);
            return false;
        }
    }
    result.paths.push_back(path);
    return true;
}

void prune_parents(const std::string& path, const std::string& stop_at,
                   std::vector<std::string>& removed) {
    std::string current = pal::path_parent(path);
    while (!current.empty() && current != stop_at && current != "/" &&
           pal::path_is_absolute(current) && current.size() > stop_at.size()) {
        Error error;
        if (!pal::remove_directory(current, error)) {
            break;
        }
        removed.push_back(current);
        current = pal::path_parent(current);
    }
}

std::string desktop_entry(const std::string& name, const std::string& exec,
                          const std::string& paste, bool make_default) {
    std::ostringstream out;
    out << "[Desktop Entry]\n"
        << "Type=Service\n"
        << "ServiceTypes=KonqPopupMenu/Plugin\n"
        << "MimeType=inode/directory;all/allfiles;\n"
        << "Actions=CopyWithDynaCopy;MoveWithDynaCopy;PasteWithDynaCopy;\n"
        << "X-KDE-Priority=TopLevel\n"
        << "X-KDE-Submenu=" << name << "\n";
    if (make_default) {
        out << "X-KDE-Ordering=1\n";
    }
    out << "Icon=edit-copy\n\n"
        << "[Desktop Action CopyWithDynaCopy]\n"
        << "Name=Copy with DynaCopy\n"
        << "Exec=" << exec << " --mode copy --src %F\n"
        << "Icon=edit-copy\n\n"
        << "[Desktop Action MoveWithDynaCopy]\n"
        << "Name=Move with DynaCopy\n"
        << "Exec=" << exec << " --mode move --src %F\n"
        << "Icon=edit-cut\n\n"
        << "[Desktop Action PasteWithDynaCopy]\n"
        << "Name=Paste with DynaCopy\n"
        << "Exec=" << paste << " --dst %f\n"
        << "Icon=edit-paste\n";
    return out.str();
}

std::string file_manager_script(const std::string& mode, const std::string& gui) {
    std::ostringstream out;
    out << "#!/bin/sh\n"
        << "# Generated by dynacopy-integrate.\n"
        << "set -eu\n"
        << "dst=\"${NAUTILUS_SCRIPT_CURRENT_URI:-${NEMO_SCRIPT_CURRENT_URI:-"
           "${CAJA_SCRIPT_CURRENT_URI:-}}}\"\n"
        << "dst=\"${dst#file://}\"\n"
        << "if command -v python3 >/dev/null 2>&1; then\n"
        << "  dst=$(python3 -c 'import sys,urllib.parse; "
           "print(urllib.parse.unquote(sys.argv[1]))' \"$dst\")\n"
        << "fi\n"
        << "if [ -n \"$dst\" ]; then\n"
        << "  exec " << gui << " --mode " << mode
        << " --auto-start --src \"$@\" --dst \"$dst\"\n"
        << "fi\n"
        << "exec " << gui << " --mode " << mode << " --auto-start --src \"$@\"\n";
    return out.str();
}

std::string paste_script(const std::string& paste) {
    std::ostringstream out;
    out << "#!/bin/sh\n"
        << "set -eu\n"
        << "dst=\"${NAUTILUS_SCRIPT_CURRENT_URI:-${NEMO_SCRIPT_CURRENT_URI:-"
           "${CAJA_SCRIPT_CURRENT_URI:-$PWD}}}\"\n"
        << "dst=\"${dst#file://}\"\n"
        << "if command -v python3 >/dev/null 2>&1; then\n"
        << "  dst=$(python3 -c 'import sys,urllib.parse; "
           "print(urllib.parse.unquote(sys.argv[1]))' \"$dst\")\n"
        << "fi\n"
        << "exec " << paste << " --dst \"$dst\"\n";
    return out.str();
}

std::string thunar_snippet(const std::string& gui, const std::string& paste) {
    std::ostringstream out;
    out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        << "<!-- Generated by dynacopy-integrate. Merge these actions into\n"
        << "     ~/.config/Thunar/uca.xml or use the Thunar Custom Actions UI. -->\n"
        << "<actions>\n"
        << "  <action>\n"
        << "    <name>Copy with DynaCopy</name>\n"
        << "    <command>" << gui << " --mode copy --src %F</command>\n"
        << "    <description>Copy selected items with DynaCopy</description>\n"
        << "    <patterns>*</patterns>\n"
        << "    <directories/>\n"
        << "  </action>\n"
        << "  <action>\n"
        << "    <name>Move with DynaCopy</name>\n"
        << "    <command>" << gui << " --mode move --src %F</command>\n"
        << "    <description>Move selected items with DynaCopy</description>\n"
        << "    <patterns>*</patterns>\n"
        << "    <directories/>\n"
        << "  </action>\n"
        << "  <action>\n"
        << "    <name>Paste with DynaCopy</name>\n"
        << "    <command>" << paste << " --dst %f</command>\n"
        << "    <description>Paste the clipboard with DynaCopy</description>\n"
        << "    <patterns>*</patterns>\n"
        << "    <directories/>\n"
        << "  </action>\n"
        << "</actions>\n";
    return out.str();
}

#if !defined(__APPLE__)
std::string agent_autostart(const std::string& agent) {
    std::ostringstream out;
    out << "[Desktop Entry]\n"
        << "Type=Application\n"
        << "Name=DynaCopy clipboard agent\n"
        << "Comment=Ctrl+C / Ctrl+X / Ctrl+V integration for file managers\n"
        << "Exec=" << agent << "\n"
        << "Terminal=false\n"
        << "X-GNOME-Autostart-enabled=true\n";
    return out.str();
}
#endif

#if defined(__APPLE__)
std::string apple_script(const std::string& gui) {
    std::ostringstream out;
    out << "-- Generated by dynacopy-integrate.\n"
        << "on run argv\n"
        << "  set dst to POSIX path of (choose folder with prompt "
           "\"DynaCopy destination\")\n"
        << "  set cmd to " << apple_quote(gui)
        << " & \" --mode copy --auto-start --src\"\n"
        << "  repeat with itemPath in argv\n"
        << "    set cmd to cmd & \" \" & quoted form of (itemPath as text)\n"
        << "  end repeat\n"
        << "  set cmd to cmd & \" --dst \" & quoted form of dst\n"
        << "  do shell script cmd\n"
        << "end run\n";
    return out.str();
}

std::string launch_agent_plist(const std::string& agent) {
    std::ostringstream out;
    out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        << "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
           "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        << "<plist version=\"1.0\"><dict>\n"
        << "  <key>Label</key><string>com.dynacopy.agent</string>\n"
        << "  <key>ProgramArguments</key><array><string>" << xml_escape(agent)
        << "</string></array>\n"
        << "  <key>RunAtLoad</key><true/>\n"
        << "</dict></plist>\n";
    return out.str();
}
#endif

struct Layout {
    std::string data;
    std::string config;
    std::string manifest;
};

Layout make_layout(const Environment& env, const Options& options) {
    Layout layout;
    layout.data = data_root(env, options);
    layout.config = config_root(env, options);
    layout.manifest = join(join(layout.data, "dynacopy"), "integration-manifest.txt");
    return layout;
}

std::vector<std::string> known_paths(const Environment& env, const Options& options) {
    const Layout layout = make_layout(env, options);
    std::vector<std::string> paths;
#if defined(__APPLE__)
    const std::string services = join(env.home, "Library/Services");
    paths.push_back(join(services, "DynaCopy.applescript"));
    paths.push_back(join(services, "DynaCopy.workflow/Contents/document.wflow"));
    paths.push_back(join(services, "DynaCopy.workflow/Contents/Info.plist"));
    paths.push_back(join(env.home, "Library/LaunchAgents/com.dynacopy.agent.plist"));
#else
    paths.push_back(join(join(layout.data, "kio/servicemenus"), "dynacopy.desktop"));
    const std::string managers[] = {"nautilus", "nemo", "caja"};
    for (const std::string& manager : managers) {
        const std::string dir = join(join(layout.data, manager), "scripts");
        paths.push_back(join(dir, "DynaCopy Copy"));
        paths.push_back(join(dir, "DynaCopy Move"));
        paths.push_back(join(dir, "DynaCopy Paste"));
    }
    paths.push_back(join(join(layout.data, "dynacopy"), "thunar-custom-actions.xml"));
    paths.push_back(join(join(layout.config, "Thunar"),
                         "dynacopy-custom-actions.xml"));
    paths.push_back(join(join(layout.data, "dynacopy"), "shell-aliases.sh"));
    paths.push_back(join(join(layout.config, "autostart"), "dynacopy-agent.desktop"));
#endif
    paths.push_back(layout.manifest);
    return paths;
}

bool write_manifest(const std::string& manifest,
                    const std::vector<std::string>& paths, Result& result) {
    std::ostringstream content;
    content << "# DynaCopy integration manifest (generated)\n";
    for (const std::string& path : paths) {
        content << path << "\n";
    }
    const std::string parent = pal::path_parent(manifest);
    Error error;
    if (!parent.empty() && !pal::create_directories(parent, error)) {
        result.ok = false;
        result.errors.push_back(error.message.empty() ? parent : error.message);
        return false;
    }
    std::ofstream stream(manifest.c_str(), std::ios::binary | std::ios::trunc);
    if (!stream) {
        result.ok = false;
        result.errors.push_back("cannot write " + manifest);
        return false;
    }
    stream << content.str();
    stream.close();
    return static_cast<bool>(stream);
}

std::vector<std::string> read_manifest(const std::string& manifest) {
    std::vector<std::string> paths;
    std::ifstream stream(manifest.c_str());
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line[0] != '#') {
            paths.push_back(line);
        }
    }
    return paths;
}

}  // namespace

Environment default_environment() {
    Environment env;
    env.home = env_value("HOME");
#if !defined(_WIN32)
    if (env.home.empty()) {
        env.home = "/tmp";
    }
#endif
    env.xdg_data_home = env_value("XDG_DATA_HOME");
    env.xdg_config_home = env_value("XDG_CONFIG_HOME");
    return env;
}

std::string shell_aliases_text() {
    return "# DynaCopy interactive shell helpers\n"
           "# Source this file from .bashrc/.zshrc if you want dcp/dmv shortcuts.\n"
           "dcp() { command dynacopy-gui --auto-start --mode copy --src \"$@\" "
           "--dst \"${DYNACOPY_DST:-$PWD}\"; }\n"
           "dmv() { command dynacopy-gui --auto-start --mode move --src \"$@\" "
           "--dst \"${DYNACOPY_DST:-$PWD}\"; }\n";
}

Result install(const Environment& environment, const Options& options) {
    Result result;
    Environment env = environment;
    if (env.home.empty()) {
        result.ok = false;
        result.errors.push_back("HOME is not set");
        return result;
    }
    const Layout layout = make_layout(env, options);
    const std::string gui = gui_command(env);
    const std::string paste = paste_command(env);
    const std::string gui_desktop = gui_desktop_command(env);
    const std::string paste_desktop = paste_desktop_command(env);
    std::vector<std::string> generated;

    const std::string desktop = desktop_entry("DynaCopy", gui_desktop, paste_desktop,
                                               options.make_default);
    const std::string service_path =
        join(join(layout.data, "kio/servicemenus"), "dynacopy.desktop");
    if (write_text(service_path, desktop, result)) {
        generated.push_back(service_path);
    }

    const std::string managers[] = {"nautilus", "nemo", "caja"};
    for (const std::string& manager : managers) {
        const std::string dir = join(join(layout.data, manager), "scripts");
        const std::string copy = join(dir, "DynaCopy Copy");
        const std::string move = join(dir, "DynaCopy Move");
        const std::string paste_path = join(dir, "DynaCopy Paste");
        if (write_text(copy, file_manager_script("copy", gui), result, true)) {
            generated.push_back(copy);
        }
        if (write_text(move, file_manager_script("move", gui), result, true)) {
            generated.push_back(move);
        }
        if (write_text(paste_path, paste_script(paste), result, true)) {
            generated.push_back(paste_path);
        }
    }

    const std::string thunar =
        join(join(layout.data, "dynacopy"), "thunar-custom-actions.xml");
    if (write_text(thunar, thunar_snippet(gui_desktop, paste_desktop), result)) {
        generated.push_back(thunar);
    }
    const std::string thunar_config =
        join(join(layout.config, "Thunar"), "dynacopy-custom-actions.xml");
    if (write_text(thunar_config, thunar_snippet(gui_desktop, paste_desktop),
                   result)) {
        generated.push_back(thunar_config);
    }

    if (options.shell_aliases) {
        const std::string aliases =
            join(join(layout.data, "dynacopy"), "shell-aliases.sh");
        if (write_text(aliases, shell_aliases_text(), result, true)) {
            generated.push_back(aliases);
            result.messages.push_back("Shell helpers installed at " + aliases);
        }
    }

    if (options.intercept_paste) {
#if defined(__APPLE__)
        const std::string plist =
            join(env.home, "Library/LaunchAgents/com.dynacopy.agent.plist");
        if (write_text(plist, launch_agent_plist(agent_plain_command(env)), result)) {
            generated.push_back(plist);
        }
#else
        const std::string autostart =
            join(join(layout.config, "autostart"), "dynacopy-agent.desktop");
        if (write_text(autostart, agent_autostart(agent_desktop_command(env)), result)) {
            generated.push_back(autostart);
        }
#endif
    }

#if defined(__APPLE__)
    const std::string services = join(env.home, "Library/Services");
    const std::string applescript = join(services, "DynaCopy.applescript");
    if (write_text(applescript, apple_script(gui_plain_command(env)), result)) {
        generated.push_back(applescript);
    }
    const std::string workflow = join(services, "DynaCopy.workflow/Contents");
    const std::string document = join(workflow, "document.wflow");
    const std::string plist = join(workflow, "Info.plist");
    const std::string workflow_document =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\"><dict><key>AMApplicationBuild</key><string>1</string>"
        "<key>AMApplicationVersion</key><string>1</string>"
        "<key>AMDocumentVersion</key><string>1</string>"
        "<key>actions</key><array><dict><key>action</key><dict>"
        "<key>AMAccepts</key><dict><key>Container</key><string>List</string>"
        "<key>Optional</key><true/><key>Types</key><array><string>com.apple.cocoa.string</string>"
        "</array></dict><key>AMActionVersion</key><string>2.0.3</string>"
        "<key>AMParameterProperties</key><dict><key>COMMAND_STRING</key><dict/>"
        "<key>CheckedForUserDefaultShell</key><dict/><key>inputMethod</key><dict/>"
        "<key>shell</key><dict/><key>source</key><dict/></dict>"
        "<key>AMProvides</key><dict><key>Container</key><string>List</string>"
        "<key>Types</key><array><string>com.apple.cocoa.string</string></array></dict>"
        "<key>ActionBundlePath</key><string>/System/Library/Automator/Run Shell Script.action</string>"
        "<key>ActionName</key><string>Run Shell Script</string>"
        "<key>ActionParameters</key><dict><key>COMMAND_STRING</key><string>"
        "dynacopy-gui --mode copy --auto-start --src \"$@\"</string>"
        "<key>CheckedForUserDefaultShell</key><true/><key>inputMethod</key><integer>1</integer>"
        "<key>shell</key><string>/bin/sh</string><key>source</key><string></string></dict>"
        "<key>BundleIdentifier</key><string>com.apple.Automator.RunShellScript</string>"
        "<key>CFBundleVersion</key><string>2.0.3</string>"
        "<key>CanShowSelectedItemsWhenRun</key><false/><key>CanShowWhenRun</key><true/>"
        "<key>Class Name</key><string>RunShellScriptAction</string>"
        "<key>InputUUID</key><string>DYNACOPY-0000-0000-0000-000000000001</string>"
        "<key>Keywords</key><array/><key>OutputUUID</key><string>DYNACOPY-0000-0000-0000-000000000002</string>"
        "<key>UUID</key><string>DYNACOPY-0000-0000-0000-000000000003</string>"
        "<key>UnlocalizedApplications</key><array/><key>arguments</key><dict/>"
        "<key>isViewVisible</key><integer>1</integer><key>location</key><string>309</string>"
        "<key>nibPath</key><string>/System/Library/Automator/Run Shell Script.action/Contents/Resources/Base.lproj/main.nib</string>"
        "</dict><key>isViewVisible</key><integer>1</integer></dict></array>"
        "<key>connectors</key><dict/><key>workflowMetaData</key><dict>"
        "<key>applicationBundleIDsByPath</key><dict/>"
        "<key>applicationPaths</key><array/><key>inputTypeIdentifier</key>"
        "<string>com.apple.Automator.fileSystemObject</string>"
        "<key>outputTypeIdentifier</key><string>com.apple.Automator.nothing</string>"
        "<key>presentationMode</key><integer>15</integer>"
        "<key>processesInput</key><integer>0</integer>"
        "<key>serviceApplicationBundleID</key><string>com.apple.finder</string>"
        "<key>serviceApplicationPath</key><string>/System/Library/CoreServices/Finder.app</string>"
        "<key>serviceInputTypeIdentifier</key><string>com.apple.Automator.fileSystemObject</string>"
        "<key>serviceOutputTypeIdentifier</key><string>com.apple.Automator.nothing</string>"
        "<key>serviceProcessesInput</key><integer>0</integer>"
        "<key>systemImageName</key><string>NSTouchBarFolder</string>"
        "<key>useAutomaticInputType</key><integer>0</integer>"
        "<key>workflowTypeIdentifier</key><string>com.apple.Automator.servicesMenu</string>"
        "</dict></dict></plist>\n";
    const std::string workflow_info =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\"><dict><key>CFBundleIdentifier</key>"
        "<string>com.dynacopy.workflow</string><key>CFBundleName</key>"
        "<string>DynaCopy</string><key>CFBundlePackageType</key><string>BNDL</string>"
        "<key>NSServices</key><array><dict><key>NSMenuItem</key><dict>"
        "<key>default</key><string>Copy with DynaCopy</string></dict>"
        "<key>NSMessage</key><string>runWorkflowAsService</string>"
        "<key>NSRequiredContext</key><dict><key>NSApplicationIdentifier</key>"
        "<string>com.apple.finder</string></dict></dict></array></dict></plist>\n";
    if (write_text(document, workflow_document, result)) {
        generated.push_back(document);
    }
    if (write_text(plist, workflow_info, result)) {
        generated.push_back(plist);
    }
#endif

    if (!write_manifest(layout.manifest, generated, result)) {
        result.ok = false;
        return result;
    }
    result.paths.push_back(layout.manifest);
    result.messages.push_back("DynaCopy integration installed");
    return result;
}

Result uninstall(const Environment& environment, const Options& options) {
    Result result;
    Environment env = environment;
    if (env.home.empty()) {
        result.ok = false;
        result.errors.push_back("HOME is not set");
        return result;
    }
    const Layout layout = make_layout(env, options);
    std::vector<std::string> paths = read_manifest(layout.manifest);
    if (paths.empty()) {
        paths = known_paths(env, options);
    }
    for (const std::string& path : paths) {
        if (remove_path(path, result)) {
            if (path.compare(0, layout.data.size(), layout.data) == 0) {
                prune_parents(path, layout.data, result.paths);
            } else if (path.compare(0, layout.config.size(), layout.config) == 0) {
                prune_parents(path, layout.config, result.paths);
            }
        }
    }
    remove_path(layout.manifest, result);
    prune_parents(layout.manifest, layout.data, result.paths);
    result.messages.push_back("DynaCopy integration uninstalled");
    return result;
}

Status status(const Environment& environment, const Options& options) {
    Status result;
    Environment env = environment;
    if (env.home.empty()) {
        result.details.push_back("HOME is not set");
        return result;
    }
    std::vector<std::string> paths = known_paths(env, options);
    const Layout layout = make_layout(env, options);
    if (pal::path_exists(layout.manifest)) {
        const std::vector<std::string> manifest = read_manifest(layout.manifest);
        if (!manifest.empty()) {
            paths = manifest;
        }
    }
    for (const std::string& path : paths) {
        if (pal::path_exists(path)) {
            result.present.push_back(path);
        } else {
            result.missing.push_back(path);
        }
    }
    result.installed = !result.present.empty();
    result.details.push_back(result.installed ? "integration detected"
                                               : "integration not installed");
    return result;
}

}  // namespace integration
}  // namespace dynacopy
