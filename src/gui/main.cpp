// DynaCopy - interactive SDL2 + Dear ImGui front end.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dynacopy/dynacopy.h"
#include "dynacopy/gui_model.h"
#include "folder_picker.h"
#include "integration_agent.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#if defined(DYNACOPY_GUI_HAS_INTEGRATION)
#include "dynacopy/integration.h"
#endif

#if !defined(SDL_MAIN_HANDLED)
#define SDL_MAIN_HANDLED
#endif
#include <SDL.h>
#include <SDL_opengl.h>

#include "imgui.h"
#include "imgui_impl_opengl2.h"
#include "imgui_impl_sdl2.h"

namespace {

constexpr std::size_t kPathBuffer = 4096;
constexpr std::size_t kSourceBuffer = 16384;
constexpr std::size_t kPatternBuffer = 4096;

std::vector<std::string> split_source_lines(const char* text) {
    std::vector<std::string> out;
    if (text == nullptr) {
        return out;
    }
    std::string current;
    for (const char* p = text; *p != '\0'; ++p) {
        if (*p == '\n' || *p == '\r') {
            std::size_t begin = 0;
            while (begin < current.size() &&
                   (current[begin] == ' ' || current[begin] == '\t')) {
                ++begin;
            }
            std::size_t end = current.size();
            while (end > begin &&
                   (current[end - 1] == ' ' || current[end - 1] == '\t')) {
                --end;
            }
            if (end > begin) {
                out.push_back(current.substr(begin, end - begin));
            }
            current.clear();
        } else {
            current.push_back(*p);
        }
    }
    std::size_t begin = 0;
    while (begin < current.size() &&
           (current[begin] == ' ' || current[begin] == '\t')) {
        ++begin;
    }
    std::size_t end = current.size();
    while (end > begin && (current[end - 1] == ' ' || current[end - 1] == '\t')) {
        --end;
    }
    if (end > begin) {
        out.push_back(current.substr(begin, end - begin));
    }
    return out;
}

std::string join_source_lines(const std::vector<std::string>& sources) {
    std::string out;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        if (i != 0) {
            out.push_back('\n');
        }
        out += sources[i];
    }
    return out;
}

struct DropZone {
    ImVec2 min;
    ImVec2 max;
    bool valid = false;
};

ImU32 log_color(dynacopy::LogLevel level) {
    switch (level) {
        case dynacopy::LogLevel::Success: return IM_COL32(112, 214, 135, 255);
        case dynacopy::LogLevel::Warning: return IM_COL32(240, 190, 92, 255);
        case dynacopy::LogLevel::Error:   return IM_COL32(242, 108, 108, 255);
        case dynacopy::LogLevel::Info:    break;
    }
    return IM_COL32(185, 195, 210, 255);
}

const char* log_label(dynacopy::LogLevel level) {
    switch (level) {
        case dynacopy::LogLevel::Success: return "OK";
        case dynacopy::LogLevel::Warning: return "WARN";
        case dynacopy::LogLevel::Error:   return "ERROR";
        case dynacopy::LogLevel::Info:    break;
    }
    return "INFO";
}

const char* profile_description(dynacopy::HardwareProfile profile) {
    switch (profile) {
        case dynacopy::HardwareProfile::LegacyHDD:
            return "2 threads and a conservative buffer queue for old mechanical drives.";
        case dynacopy::HardwareProfile::BalancedSSD:
            return "6 threads: a good default for SATA and mainstream NVMe drives.";
        case dynacopy::HardwareProfile::NVMeBeast:
            return "16 threads and deep queues for PCIe 4/5 NVMe arrays.";
        case dynacopy::HardwareProfile::Custom:
            return "Use the thread count below without a profile preset.";
    }
    return "";
}

std::string format_rate(std::uint64_t kbps) {
    if (kbps == 0) {
        return "Unlimited";
    }
    if (kbps >= 1024) {
        char buffer[48];
        std::snprintf(buffer, sizeof(buffer), "%.1f MiB/s",
                      static_cast<double>(kbps) / 1024.0);
        return buffer;
    }
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "%llu KiB/s",
                  static_cast<unsigned long long>(kbps));
    return buffer;
}

std::string format_mtime(std::int64_t seconds) {
    std::time_t value = static_cast<std::time_t>(seconds);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &value);
#else
    localtime_r(&value, &local);
#endif
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &local);
    return buffer;
}

class GuiApp {
public:
    ~GuiApp() { shutdown(); }

    bool initialize(int argc, char** argv) {
        const dynacopy::GuiLaunchOptions launch =
            dynacopy::parse_launch_args(argc, argv);
        if (!launch.error.empty()) {
            std::fprintf(stderr, "dynacopy-gui: %s\n", launch.error.c_str());
            return false;
        }
        bool explicit_destination = false;
        bool explicit_sources = false;
        for (int i = 1; i < argc; ++i) {
            if (std::strcmp(argv[i], "--dst") == 0) {
                explicit_destination = true;
            } else if (std::strcmp(argv[i], "--src") == 0) {
                explicit_sources = true;
            }
        }
        std::vector<std::string> sources = launch.sources;
        std::string destination = launch.destination;
        bool legacy_positional = false;
        // Preserve the pre-M5 `dynacopy-gui <source> <destination>` form.
        if (!explicit_destination && !explicit_sources && sources.size() == 2) {
            destination = sources[1];
            sources.resize(1);
            legacy_positional = true;
        }
        if (!sources.empty()) {
            if (legacy_positional) {
                controller_.view_model().settings().source = sources.front();
            } else {
                controller_.view_model().settings().sources = sources;
                controller_.view_model().settings().source = sources.front();
            }
            const std::string joined = join_source_lines(sources);
            set_buffer(source_list_buffer_, kSourceBuffer, joined);
        }
        if (!destination.empty()) {
            controller_.view_model().settings().destination = destination;
            set_buffer(destination_buffer_, kPathBuffer, destination);
        }
        dynacopy::GuiSettings& settings = controller_.view_model().settings();
        settings.mode = launch.mode;
        auto_start_ = launch.auto_start;
        focus_destination_ = !sources.empty() && destination.empty();

        dynacopy::Config config;
        if (dynacopy::load_default_config(config)) {
            dynacopy::apply_config_to_gui_settings(config, settings);
        }
        app_dir_ = dynacopy::pal::path_parent(argv[0]);
        if (app_dir_ == "." || app_dir_ == "/") {
            app_dir_.clear();
        }
        dashboard_mode_ = sources.empty() && destination.empty();
        compact_ = launch.auto_start && !sources.empty() && !destination.empty();
        show_setup_ = !compact_;
        speed_slider_kbps_ =
            static_cast<int>(std::min<std::uint64_t>(settings.speed_limit_kbps, 1u << 20));

        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
            std::fprintf(stderr, "dynacopy-gui: SDL_Init failed: %s\n", SDL_GetError());
            return false;
        }
        sdl_ready_ = true;
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
        SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);

        window_ = SDL_CreateWindow(
            "DynaCopy " DYNACOPY_VERSION_STRING, SDL_WINDOWPOS_CENTERED,
            SDL_WINDOWPOS_CENTERED, 1120, 820,
            SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
        if (window_ == nullptr) {
            std::fprintf(stderr, "dynacopy-gui: SDL_CreateWindow failed: %s\n",
                         SDL_GetError());
            return false;
        }
        gl_context_ = SDL_GL_CreateContext(window_);
        if (gl_context_ == nullptr) {
            std::fprintf(stderr, "dynacopy-gui: SDL_GL_CreateContext failed: %s\n",
                         SDL_GetError());
            return false;
        }
        SDL_GL_MakeCurrent(window_, gl_context_);
        SDL_GL_SetSwapInterval(1);
        SDL_EventState(SDL_DROPFILE, SDL_ENABLE);

        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        imgui_context_ = true;
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        apply_theme(true);

        if (!ImGui_ImplSDL2_InitForOpenGL(window_, gl_context_)) {
            std::fprintf(stderr, "dynacopy-gui: ImGui SDL2 backend init failed\n");
            return false;
        }
        imgui_sdl_ready_ = true;
        if (!ImGui_ImplOpenGL2_Init()) {
            std::fprintf(stderr, "dynacopy-gui: ImGui OpenGL2 backend init failed\n");
            return false;
        }
        imgui_gl_ready_ = true;
        return true;
    }

    void start_if_requested() {
        if (!auto_start_) {
            return;
        }
        auto_start_ = false;
        if (controller_.view_model().can_start()) {
            dashboard_mode_ = false;
            controller_.start();
        } else {
            controller_.view_model().add_log(
                dynacopy::LogLevel::Warning,
                "Auto-start requested but sources/destination are incomplete.");
        }
    }

    int run() {
        bool done = false;
        while (!done) {
            SDL_Event event;
            while (SDL_PollEvent(&event) != 0) {
                ImGui_ImplSDL2_ProcessEvent(&event);
                if (event.type == SDL_QUIT) {
                    done = true;
                } else if (event.type == SDL_WINDOWEVENT &&
                           event.window.event == SDL_WINDOWEVENT_CLOSE &&
                           event.window.windowID == SDL_GetWindowID(window_)) {
                    done = true;
                } else if (event.type == SDL_DROPFILE && event.drop.file != nullptr) {
                    pending_drop_path_ = event.drop.file;
                    int mouse_x = 0;
                    int mouse_y = 0;
                    SDL_GetMouseState(&mouse_x, &mouse_y);
                    pending_drop_x_ = static_cast<float>(mouse_x);
                    pending_drop_y_ = static_cast<float>(mouse_y);
                    pending_drop_ = true;
                    SDL_free(event.drop.file);
                }
            }

            controller_.update();
            ImGui_ImplOpenGL2_NewFrame();
            ImGui_ImplSDL2_NewFrame();
            ImGui::NewFrame();
            draw();
            ImGui::Render();

            int width = 0;
            int height = 0;
            SDL_GL_GetDrawableSize(window_, &width, &height);
            glViewport(0, 0, width, height);
            glClearColor(0.035f, 0.042f, 0.055f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
            SDL_GL_SwapWindow(window_);
        }
        return 0;
    }

private:
    static void apply_theme(bool dark) {
        if (dark) {
            ImGui::StyleColorsDark();
        } else {
            ImGui::StyleColorsLight();
        }
        ImGuiStyle& style = ImGui::GetStyle();
        style.WindowRounding = 6.0f;
        style.ChildRounding = 5.0f;
        style.FrameRounding = 4.0f;
        style.PopupRounding = 4.0f;
        style.ScrollbarRounding = 4.0f;
        style.GrabRounding = 4.0f;
        if (dark) {
            style.Colors[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.065f, 0.085f, 1.0f);
            style.Colors[ImGuiCol_ChildBg] = ImVec4(0.075f, 0.087f, 0.115f, 1.0f);
            style.Colors[ImGuiCol_FrameBg] = ImVec4(0.11f, 0.13f, 0.17f, 1.0f);
            style.Colors[ImGuiCol_Button] = ImVec4(0.16f, 0.34f, 0.52f, 1.0f);
            style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.20f, 0.43f, 0.64f, 1.0f);
            style.Colors[ImGuiCol_ButtonActive] = ImVec4(0.12f, 0.27f, 0.43f, 1.0f);
        }
    }

    static void set_buffer(char* buffer, std::size_t capacity, const std::string& text) {
        if (capacity == 0) {
            return;
        }
        std::snprintf(buffer, capacity, "%s", text.c_str());
    }

    static void copy_buffer(char* destination, std::size_t capacity,
                            const char* source) {
        if (capacity == 0) {
            return;
        }
        std::snprintf(destination, capacity, "%s", source != nullptr ? source : "");
    }

    void shutdown() {
        save_defaults();
        agent_.stop();
        controller_.cancel();
        if (imgui_gl_ready_) {
            ImGui_ImplOpenGL2_Shutdown();
            imgui_gl_ready_ = false;
        }
        if (imgui_sdl_ready_) {
            ImGui_ImplSDL2_Shutdown();
            imgui_sdl_ready_ = false;
        }
        if (imgui_context_) {
            ImGui::DestroyContext();
            imgui_context_ = false;
        }
        if (gl_context_ != nullptr) {
            SDL_GL_DeleteContext(gl_context_);
            gl_context_ = nullptr;
        }
        if (window_ != nullptr) {
            SDL_DestroyWindow(window_);
            window_ = nullptr;
        }
        if (sdl_ready_) {
            SDL_Quit();
            sdl_ready_ = false;
        }
    }

    void apply_pending_drop() {
        if (!pending_drop_) {
            return;
        }
        pending_drop_ = false;
        if (controller_.running()) {
            if (controller_.enqueue(pending_drop_path_)) {
                controller_.view_model().add_log(
                    dynacopy::LogLevel::Info,
                    "Queued during transfer: " + pending_drop_path_);
            }
            return;
        }
        bool to_source = true;
        if (destination_zone_.valid) {
            const bool in_destination =
                pending_drop_x_ >= destination_zone_.min.x &&
                pending_drop_x_ <= destination_zone_.max.x &&
                pending_drop_y_ >= destination_zone_.min.y &&
                pending_drop_y_ <= destination_zone_.max.y;
            if (in_destination) {
                to_source = false;
            }
        }
        if (to_source) {
            std::vector<std::string>& sources =
                controller_.view_model().settings().sources;
            if (std::find(sources.begin(), sources.end(), pending_drop_path_) ==
                sources.end()) {
                sources.push_back(pending_drop_path_);
            }
            controller_.view_model().settings().source = sources.front();
            const std::string joined = join_source_lines(sources);
            set_buffer(source_list_buffer_, kSourceBuffer, joined);
            controller_.view_model().add_log(
                dynacopy::LogLevel::Info, "Source added: " + pending_drop_path_);
        } else {
            copy_buffer(destination_buffer_, kPathBuffer,
                        pending_drop_path_.c_str());
            controller_.view_model().settings().destination = pending_drop_path_;
            controller_.view_model().add_log(
                dynacopy::LogLevel::Info, "Destination: " + pending_drop_path_);
        }
    }

    void draw() {
        ImGuiIO& io = ImGui::GetIO();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("DynaCopy", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoBringToFrontOnFocus |
                         ImGuiWindowFlags_AlwaysVerticalScrollbar);

        dynacopy::TransferViewModel& view = controller_.view_model();

        ImGui::TextColored(ImVec4(0.36f, 0.78f, 0.98f, 1.0f), "DynaCopy");
        ImGui::SameLine();
        ImGui::TextDisabled("parallel file transfer");
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.55f, 0.65f, 0.78f, 1.0f), "|  %s",
                           dynacopy::to_string(view.state()));
        ImGui::SameLine();
        ImGui::TextDisabled("%s", DYNACOPY_VERSION_STRING);
        ImGui::SameLine();
        if (ImGui::SmallButton(dark_theme_ ? "Light theme" : "Dark theme")) {
            dark_theme_ = !dark_theme_;
            apply_theme(dark_theme_);
        }
        if (!dashboard_mode_ && !view.is_active()) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Dashboard")) {
                dashboard_mode_ = true;
            }
        }
        ImGui::Separator();

        if (dashboard_mode_ && !view.is_active()) {
            draw_control_center();
        } else {
            draw_transfer_view();
        }
        draw_prompts();
        apply_pending_drop();

        ImGui::End();
    }

    void draw_transfer_view() {
        dynacopy::TransferViewModel& view = controller_.view_model();
        const bool active = view.is_active();
        if (!compact_ || show_setup_) {
            draw_path_cards(active);
            draw_options(active);
        }
        if (compact_) {
            ImGui::Checkbox("Show setup", &show_setup_);
        }
        draw_controls(active);
        draw_speed_limiter();
        draw_queue_panel();
        draw_dashboard();
        draw_logs();
    }

    void draw_control_center() {
        dynacopy::TransferViewModel& view = controller_.view_model();
        ImGui::TextColored(ImVec4(0.36f, 0.78f, 0.98f, 1.0f), "Control Center");
        ImGui::TextDisabled(
            "Set DynaCopy up once; file-manager menus, the paste agent and defaults "
            "are remembered in dynacopy.ini.");
        ImGui::Separator();

        if (ImGui::BeginTabBar("##dashboard_tabs")) {
            if (ImGui::BeginTabItem("Control Center")) {
                draw_integration_card();
                draw_profile_card();
                draw_preferences_card();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Manual Copy")) {
                draw_path_cards(false);
                draw_options(false);
                ImGui::BeginDisabled(!view.can_start());
                if (ImGui::Button("Start copy", ImVec2(160, 34))) {
                    if (controller_.start()) {
                        dashboard_mode_ = false;
                        compact_ = false;
                    }
                }
                ImGui::EndDisabled();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }

    void draw_integration_card() {
        dynacopy::GuiSettings& settings = controller_.view_model().settings();
        ImGui::BeginChild("integration_card", ImVec2(0, 132), true);
        ImGui::TextUnformatted("Default OS integration & paste agent");
        bool enabled = settings.integration_enabled;
        if (ImGui::Checkbox("Enable DynaCopy Default OS Integration & Paste Agent",
                            &enabled)) {
            settings.integration_enabled = enabled;
            apply_integration(enabled);
            save_defaults();
        }
        ImGui::TextWrapped("%s",
                           integration_status_text_.empty()
                               ? "Adds file-manager menus and starts the clipboard watcher."
                               : integration_status_text_.c_str());
        ImGui::TextDisabled("Agent: %s", agent_.running() ? "running" : "stopped");
        ImGui::EndChild();
    }

    void draw_profile_card() {
        dynacopy::GuiSettings& settings = controller_.view_model().settings();
        ImGui::BeginChild("profile_card", ImVec2(0, 168), true);
        ImGui::TextUnformatted("Hardware profile");
        const char* labels[] = {
            dynacopy::profile_label(dynacopy::HardwareProfile::LegacyHDD),
            dynacopy::profile_label(dynacopy::HardwareProfile::BalancedSSD),
            dynacopy::profile_label(dynacopy::HardwareProfile::NVMeBeast),
            dynacopy::profile_label(dynacopy::HardwareProfile::Custom)};
        int profile = static_cast<int>(settings.profile);
        ImGui::SetNextItemWidth(260.0f);
        if (ImGui::Combo("##profile", &profile, labels, 4)) {
            settings.profile = static_cast<dynacopy::HardwareProfile>(profile);
            dynacopy::Config config = dynacopy::gui_settings_to_config(settings);
            dynacopy::apply_profile(config, settings.profile);
            dynacopy::apply_config_to_gui_settings(config, settings);
            save_defaults();
        }
        ImGui::TextDisabled("%s", profile_description(settings.profile));

        int threads = static_cast<int>(settings.threads);
        ImGui::SetNextItemWidth(180.0f);
        if (ImGui::SliderInt("Threads##profile", &threads, 0, 64,
                             threads == 0 ? "auto" : "%d")) {
            settings.threads = static_cast<unsigned>(threads);
        }
        ImGui::SameLine();
        if (ImGui::Button("Save as default")) {
            save_defaults();
            controller_.view_model().add_log(
                dynacopy::LogLevel::Success,
                "Defaults saved to " + dynacopy::default_config_path());
        }
        ImGui::EndChild();
    }

    void draw_preferences_card() {
        dynacopy::GuiSettings& settings = controller_.view_model().settings();
        ImGui::BeginChild("prefs_card", ImVec2(0, 200), true);
        ImGui::TextUnformatted("Default transfer preferences");
        ImGui::Checkbox("Verify (xxHash64)", &settings.verify);
        ImGui::SameLine();
        ImGui::Checkbox("Preserve timestamps", &settings.preserve_times);
        ImGui::SameLine();
        ImGui::Checkbox("Skip disk-space check", &settings.skip_space_check);

        const char* collisions[] = {"Ask", "Overwrite", "Overwrite if newer",
                                    "Skip", "Rename", "Cancel"};
        int collision = static_cast<int>(settings.collision);
        ImGui::SetNextItemWidth(240.0f);
        if (ImGui::Combo("On conflict", &collision, collisions, 6)) {
            settings.collision = static_cast<dynacopy::CollisionPolicy>(collision);
            settings.no_overwrite =
                settings.collision == dynacopy::CollisionPolicy::Skip;
            save_defaults();
        }
        draw_speed_limiter();
        ImGui::EndChild();
    }

    void draw_speed_limiter() {
        dynacopy::GuiSettings& settings = controller_.view_model().settings();
        ImGui::TextUnformatted("Speed limiter");
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.36f, 0.78f, 0.98f, 1.0f), "%s",
                           format_rate(settings.speed_limit_kbps).c_str());
        int kbps = speed_slider_kbps_;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderInt("##speed_limit", &kbps, 0, 102400,
                             kbps == 0 ? "Unlimited" : "%d KiB/s",
                             ImGuiSliderFlags_Logarithmic)) {
            speed_slider_kbps_ = kbps;
            controller_.set_speed_limit_kbps(static_cast<std::uint64_t>(kbps));
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            save_defaults();
        }
        const std::uint64_t presets[] = {0, 1024, 5120, 20480, 102400};
        const char* labels[] = {"Unlimited", "1 MiB/s", "5 MiB/s", "20 MiB/s",
                                "100 MiB/s"};
        for (int i = 0; i < 5; ++i) {
            if (i != 0) {
                ImGui::SameLine();
            }
            if (ImGui::SmallButton(labels[i])) {
                speed_slider_kbps_ = static_cast<int>(presets[i]);
                controller_.set_speed_limit_kbps(presets[i]);
            }
        }
        ImGui::TextDisabled("Changes apply live, without restarting the transfer.");
    }

    void draw_queue_panel() {
        const std::vector<dynacopy::QueuedItem> items = controller_.queue().items();
        char header[72];
        std::snprintf(header, sizeof(header), "Queued Files (%zu pending)",
                      controller_.queue().pending_count());
        if (!ImGui::CollapsingHeader(header, ImGuiTreeNodeFlags_DefaultOpen)) {
            return;
        }
        int remove_index = -1;
        int skip_index = -1;
        for (std::size_t i = 0; i < items.size(); ++i) {
            const dynacopy::QueuedItem& item = items[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TextUnformatted(item.source.c_str());
            ImGui::SameLine();
            if (item.skipped) {
                ImGui::TextDisabled("skipped");
            } else if (item.started) {
                ImGui::TextDisabled("in progress / done");
            } else {
                if (ImGui::SmallButton("Skip")) {
                    skip_index = static_cast<int>(i);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Remove")) {
                    remove_index = static_cast<int>(i);
                }
            }
            ImGui::PopID();
        }
        if (items.empty()) {
            ImGui::TextDisabled("Nothing queued.");
        }
        if (skip_index >= 0) {
            controller_.skip_queued(static_cast<std::size_t>(skip_index));
        }
        if (remove_index >= 0) {
            controller_.remove_queued(static_cast<std::size_t>(remove_index));
        }
        ImGui::SetNextItemWidth(-90.0f);
        if (ImGui::InputTextWithHint("##queue_add", "Append a path...",
                                     queue_add_buffer_, kPathBuffer,
                                     ImGuiInputTextFlags_EnterReturnsTrue) &&
            queue_add_buffer_[0] != '\0' && controller_.enqueue(queue_add_buffer_)) {
            queue_add_buffer_[0] = '\0';
        }
        ImGui::SameLine();
        if (ImGui::Button("Add") && queue_add_buffer_[0] != '\0' &&
            controller_.enqueue(queue_add_buffer_)) {
            queue_add_buffer_[0] = '\0';
        }
        ImGui::TextDisabled(
            "Drop files anywhere in this window to append them mid-transfer.");
    }

    void draw_prompts() {
        const dynacopy::GuiController::CollisionPrompt prompt =
            controller_.collision_prompt();
        if (prompt.active && !collision_popup_open_) {
            ImGui::OpenPopup("File Exists");
            collision_popup_open_ = true;
            collision_info_ = prompt.info;
            collision_apply_all_ = false;
        } else if (!prompt.active) {
            collision_popup_open_ = false;
        }
        if (ImGui::BeginPopupModal("File Exists", nullptr,
                                   ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("A file with the same name already exists.");
            ImGui::Separator();
            ImGui::Text("Source: %s", collision_info_.source.c_str());
            ImGui::Text("        %s   %s",
                        dynacopy::TransferViewModel::format_bytes(
                            collision_info_.source_size)
                            .c_str(),
                        format_mtime(collision_info_.source_mtime_sec).c_str());
            ImGui::Spacing();
            ImGui::Text("Destination: %s", collision_info_.destination.c_str());
            ImGui::Text("             %s   %s",
                        dynacopy::TransferViewModel::format_bytes(
                            collision_info_.destination_size)
                            .c_str(),
                        format_mtime(collision_info_.destination_mtime_sec).c_str());
            ImGui::Spacing();
            ImGui::Checkbox("Apply to all remaining conflicts",
                            &collision_apply_all_);
            const bool apply_all = collision_apply_all_;
            if (ImGui::Button("Overwrite", ImVec2(120, 30))) {
                controller_.answer_collision(dynacopy::CollisionDecision::Overwrite,
                                             apply_all);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Overwrite if Newer", ImVec2(150, 30))) {
                controller_.answer_collision(
                    dynacopy::CollisionDecision::OverwriteIfNewer, apply_all);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Skip", ImVec2(90, 30))) {
                controller_.answer_collision(dynacopy::CollisionDecision::Skip,
                                             apply_all);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Rename", ImVec2(90, 30))) {
                controller_.answer_collision(dynacopy::CollisionDecision::Rename,
                                             apply_all);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(90, 30))) {
                controller_.answer_collision(dynacopy::CollisionDecision::Cancel,
                                             apply_all);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        const dynacopy::GuiController::DiskSpacePrompt space =
            controller_.disk_space_prompt();
        if (space.active && !disk_popup_open_) {
            ImGui::OpenPopup("Insufficient Disk Space");
            disk_popup_open_ = true;
            disk_info_ = space.info;
            disk_recheck_available_ = space.info.available_bytes;
        } else if (!space.active) {
            disk_popup_open_ = false;
        }
        if (ImGui::BeginPopupModal("Insufficient Disk Space", nullptr,
                                   ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted(
                "The destination does not have enough free space for this transfer.");
            ImGui::Separator();
            ImGui::Text("Required:  %s",
                        dynacopy::TransferViewModel::format_bytes(
                            disk_info_.required_bytes)
                            .c_str());
            ImGui::Text("Available: %s",
                        dynacopy::TransferViewModel::format_bytes(
                            disk_recheck_available_)
                            .c_str());
            if (disk_recheck_available_ < disk_info_.required_bytes) {
                ImGui::TextColored(
                    ImVec4(0.95f, 0.55f, 0.35f, 1.0f), "Short by %s",
                    dynacopy::TransferViewModel::format_bytes(
                        disk_info_.required_bytes - disk_recheck_available_)
                        .c_str());
            }
            ImGui::Spacing();
            if (ImGui::Button("Continue Anyway", ImVec2(150, 30))) {
                controller_.answer_disk_space(true);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Recheck", ImVec2(100, 30))) {
                disk_recheck_available_ = dynacopy::pal::get_available_disk_space(
                    controller_.view_model().settings().destination);
                if (disk_recheck_available_ >= disk_info_.required_bytes) {
                    controller_.answer_disk_space(true);
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(100, 30))) {
                controller_.answer_disk_space(false);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }

    void save_defaults() {
        const dynacopy::Config config = dynacopy::gui_settings_to_config(
            controller_.view_model().settings());
        const std::string path = dynacopy::default_config_path();
        if (!dynacopy::save_config_file(path, config)) {
            controller_.view_model().add_log(
                dynacopy::LogLevel::Warning, "Could not save defaults to " + path);
        }
    }

    void apply_integration(bool enable) {
        dynacopy::GuiSettings& settings = controller_.view_model().settings();
#if defined(DYNACOPY_GUI_HAS_INTEGRATION)
        dynacopy::integration::Environment environment =
            dynacopy::integration::default_environment();
        environment.app_dir = app_dir_;
        dynacopy::integration::Options options;
        options.intercept_paste = true;
        const dynacopy::integration::Result result =
            enable ? dynacopy::integration::install(environment, options)
                   : dynacopy::integration::uninstall(environment, options);
        for (const std::string& message : result.messages) {
            controller_.view_model().add_log(dynacopy::LogLevel::Info, message);
        }
        for (const std::string& error : result.errors) {
            controller_.view_model().add_log(dynacopy::LogLevel::Error, error);
        }
        settings.intercept_paste = enable;
        if (enable) {
            std::string error;
            if (!agent_.start(app_dir_, error)) {
                controller_.view_model().add_log(dynacopy::LogLevel::Warning,
                                                 error);
                integration_status_text_ =
                    "Integration installed, but the paste agent did not start.";
            } else {
                integration_status_text_ =
                    "Integration enabled; the paste agent is running.";
            }
        } else {
            agent_.stop();
            integration_status_text_ = "Integration disabled.";
        }
#else
        (void)enable;
        settings.intercept_paste = enable;
        integration_status_text_ =
            "Integration tools were not built (DYNACOPY_BUILD_INTEGRATION=OFF).";
#endif
    }

    void draw_path_cards(bool active) {
        dynacopy::TransferViewModel& view = controller_.view_model();
        dynacopy::GuiSettings& settings = view.settings();

        ImGui::BeginChild("source_card", ImVec2(0, 118), true,
                          ImGuiWindowFlags_NoScrollbar);
        source_zone_.min = ImGui::GetWindowPos();
        source_zone_.max = ImVec2(source_zone_.min.x + ImGui::GetWindowSize().x,
                                  source_zone_.min.y + ImGui::GetWindowSize().y);
        source_zone_.valid = true;
        ImGui::TextUnformatted("Source items (one path per line)");
        ImGui::SetNextItemWidth(-110.0f);
        ImGui::BeginDisabled(active);
        if (ImGui::InputTextMultiline("##sources", source_list_buffer_,
                                      kSourceBuffer, ImVec2(-110, 64))) {
            settings.sources = split_source_lines(source_list_buffer_);
            settings.source = settings.sources.empty() ? std::string()
                                                       : settings.sources.front();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(active);
        if (ImGui::Button("Add folder##source", ImVec2(96, 0))) {
            std::string picked;
            if (dynacopy::gui::pick_folder(picked)) {
                if (std::find(settings.sources.begin(), settings.sources.end(),
                              picked) == settings.sources.end()) {
                    settings.sources.push_back(picked);
                }
                settings.source = settings.sources.front();
                const std::string joined = join_source_lines(settings.sources);
                set_buffer(source_list_buffer_, kSourceBuffer, joined);
                view.add_log(dynacopy::LogLevel::Info, "Source added: " + picked);
            } else {
                view.add_log(dynacopy::LogLevel::Warning,
                             "No folder picker available; type a path or install "
                             "zenity/kdialog.");
            }
        }
        ImGui::EndDisabled();
        ImGui::TextDisabled("Drop folders/files here or type paths");
        ImGui::EndChild();

        ImGui::BeginChild("destination_card", ImVec2(0, 88), true,
                          ImGuiWindowFlags_NoScrollbar);
        destination_zone_.min = ImGui::GetWindowPos();
        destination_zone_.max =
            ImVec2(destination_zone_.min.x + ImGui::GetWindowSize().x,
                   destination_zone_.min.y + ImGui::GetWindowSize().y);
        destination_zone_.valid = true;
        ImGui::TextUnformatted("Destination folder");
        ImGui::SetNextItemWidth(-110.0f);
        if (focus_destination_) {
            ImGui::SetKeyboardFocusHere();
            focus_destination_ = false;
        }
        ImGui::BeginDisabled(active);
        if (ImGui::InputText("##destination", destination_buffer_, kPathBuffer)) {
            settings.destination = destination_buffer_;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(active);
        if (ImGui::Button("Browse##destination", ImVec2(96, 0))) {
            std::string picked;
            if (dynacopy::gui::pick_folder(picked)) {
                copy_buffer(destination_buffer_, kPathBuffer, picked.c_str());
                settings.destination = picked;
                view.add_log(dynacopy::LogLevel::Info, "Destination: " + picked);
            } else {
                view.add_log(dynacopy::LogLevel::Warning,
                             "No folder picker available; type a path or install "
                             "zenity/kdialog.");
            }
        }
        ImGui::EndDisabled();
        ImGui::TextDisabled("Drop a folder here or type a path");
        ImGui::EndChild();
    }

    void draw_options(bool active) {
        dynacopy::TransferViewModel& view = controller_.view_model();
        dynacopy::GuiSettings& settings = view.settings();
        ImGui::BeginDisabled(active);
        if (ImGui::CollapsingHeader("Mode & Options",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
            const char* modes[] = {"Standard copy", "Sync", "Mirror", "Move"};
            int mode = static_cast<int>(settings.mode);
            ImGui::SetNextItemWidth(220);
            if (ImGui::Combo("Mode", &mode, modes,
                             static_cast<int>(sizeof(modes) / sizeof(modes[0])))) {
                settings.mode = static_cast<dynacopy::TransferMode>(mode);
            }
            ImGui::SameLine();
            ImGui::Checkbox("Verify (xxHash64)", &settings.verify);
            ImGui::SameLine();
            ImGui::Checkbox("Preserve times", &settings.preserve_times);
            ImGui::Checkbox("No overwrite", &settings.no_overwrite);
            ImGui::SameLine();
            ImGui::Checkbox("Dry run", &settings.dry_run);
            ImGui::SameLine();
            ImGui::Checkbox("Clipboard paste agent", &settings.intercept_paste);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(
                    "Opt-in Ctrl+V interceptor; install it with "
                    "dynacopy-integrate install --intercept-paste");
            }

            int threads = static_cast<int>(settings.threads);
            ImGui::SetNextItemWidth(180);
            if (ImGui::SliderInt("Threads", &threads, 0, 64,
                                 threads == 0 ? "auto" : "%d")) {
                settings.threads = static_cast<unsigned>(threads);
            }
            ImGui::SameLine();
            int retries = static_cast<int>(settings.retries);
            ImGui::SetNextItemWidth(160);
            if (ImGui::SliderInt("Retries", &retries, 0, 10)) {
                settings.retries = static_cast<unsigned>(retries);
            }

            const char* symlink_modes[] = {"Skip", "Preserve", "Follow"};
            int symlink = 0;
            if (settings.symlinks == dynacopy::SymlinkPolicy::CopyLink) {
                symlink = 1;
            } else if (settings.symlinks == dynacopy::SymlinkPolicy::Dereference) {
                symlink = 2;
            }
            ImGui::SetNextItemWidth(180);
            if (ImGui::Combo("Symlinks", &symlink, symlink_modes, 3)) {
                settings.symlinks = symlink == 0
                                        ? dynacopy::SymlinkPolicy::Skip
                                        : (symlink == 1
                                               ? dynacopy::SymlinkPolicy::CopyLink
                                               : dynacopy::SymlinkPolicy::Dereference);
            }

            ImGui::TextUnformatted("Exclude patterns (one per line or comma separated)");
            if (ImGui::InputTextMultiline("##excludes", exclude_buffer_,
                                          kPatternBuffer, ImVec2(-1, 64))) {
                settings.excludes = exclude_buffer_;
            }
            ImGui::TextUnformatted("Include patterns (optional whitelist)");
            if (ImGui::InputTextMultiline("##includes", include_buffer_,
                                          kPatternBuffer, ImVec2(-1, 54))) {
                settings.includes = include_buffer_;
            }
        }
        ImGui::EndDisabled();
    }

    void draw_controls(bool active) {
        dynacopy::TransferViewModel& view = controller_.view_model();
        const dynacopy::CopyState state = view.state();
        const bool running = state == dynacopy::CopyState::Running;
        const bool paused = state == dynacopy::CopyState::Paused;

        ImGui::BeginDisabled(active || !view.can_start());
        if (ImGui::Button("Start", ImVec2(110, 34))) {
            if (controller_.start()) {
                dashboard_mode_ = false;
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!running);
        if (ImGui::Button("Pause", ImVec2(110, 34))) {
            controller_.pause();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!paused);
        if (ImGui::Button("Resume", ImVec2(110, 34))) {
            controller_.resume();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!active || state == dynacopy::CopyState::Cancelling);
        if (ImGui::Button("Cancel", ImVec2(110, 34))) {
            controller_.cancel();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("State: %s", dynacopy::to_string(state));
    }

    void draw_dashboard() {
        dynacopy::TransferViewModel& view = controller_.view_model();
        const dynacopy::ProgressSnapshot& progress = view.progress();

        ImGui::Separator();
        ImGui::TextUnformatted("Transfer");
        const double fraction = view.progress_fraction();
        char overlay[160];
        std::snprintf(overlay, sizeof(overlay), "%.1f%%  %s / %s", fraction * 100.0,
                      dynacopy::TransferViewModel::format_bytes(
                          progress.bytes_copied + progress.bytes_skipped)
                          .c_str(),
                      dynacopy::TransferViewModel::format_bytes(progress.total_bytes)
                          .c_str());
        ImGui::ProgressBar(static_cast<float>(fraction), ImVec2(-1, 26), overlay);

        const std::string current =
            progress.current_file.empty() ? "Waiting for a transfer..." : progress.current_file;
        ImGui::TextWrapped("Current: %s", current.c_str());
        if (progress.current_file_size > 0) {
            const double file_fraction =
                std::min(1.0, static_cast<double>(progress.current_file_bytes) /
                                  static_cast<double>(progress.current_file_size));
            char file_overlay[128];
            std::snprintf(file_overlay, sizeof(file_overlay), "%s / %s",
                          dynacopy::TransferViewModel::format_bytes(
                              progress.current_file_bytes)
                              .c_str(),
                          dynacopy::TransferViewModel::format_bytes(
                              progress.current_file_size)
                              .c_str());
            ImGui::ProgressBar(static_cast<float>(file_fraction), ImVec2(-1, 16),
                               file_overlay);
        }

        if (ImGui::BeginTable("stats", 4,
                              ImGuiTableFlags_SizingStretchProp |
                                  ImGuiTableFlags_BordersInnerV)) {
            ImGui::TableNextColumn();
            ImGui::TextDisabled("Elapsed");
            ImGui::TextUnformatted(
                dynacopy::TransferViewModel::format_duration(progress.elapsed_seconds)
                    .c_str());
            ImGui::TableNextColumn();
            ImGui::TextDisabled("ETA");
            ImGui::TextUnformatted(
                dynacopy::TransferViewModel::format_eta(view.eta_seconds()).c_str());
            ImGui::TableNextColumn();
            ImGui::TextDisabled("Speed");
            ImGui::TextUnformatted(
                dynacopy::TransferViewModel::format_speed(view.current_speed_mib())
                    .c_str());
            ImGui::TableNextColumn();
            ImGui::TextDisabled("Workers");
            ImGui::Text("%u", progress.active_workers);
            ImGui::EndTable();
        }

        ImGui::Text("Files  copied %llu   skipped %llu   failed %llu   verified %llu",
                    static_cast<unsigned long long>(progress.files_copied),
                    static_cast<unsigned long long>(progress.files_skipped),
                    static_cast<unsigned long long>(progress.files_failed),
                    static_cast<unsigned long long>(progress.files_verified));
        draw_speed_graph(view.speed_history());
    }

    void draw_speed_graph(const std::vector<dynacopy::SpeedSample>& samples) {
        const ImVec2 size(ImGui::GetContentRegionAvail().x, 150.0f);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::Dummy(size);
        ImDrawList* draw_list = ImGui::GetWindowDrawList();
        const ImVec2 end(origin.x + size.x, origin.y + size.y);
        draw_list->AddRectFilled(origin, end, IM_COL32(17, 22, 31, 255), 5.0f);
        draw_list->AddRect(origin, end, IM_COL32(44, 55, 72, 255), 5.0f);

        double max_speed = 1.0;
        for (const dynacopy::SpeedSample& sample : samples) {
            max_speed = std::max(max_speed, sample.mib_per_second);
        }
        max_speed *= 1.15;
        const float graph_top = origin.y + 10.0f;
        const float graph_bottom = end.y - 18.0f;
        for (int line = 0; line <= 4; ++line) {
            const float t = static_cast<float>(line) / 4.0f;
            const float y = graph_bottom - t * (graph_bottom - graph_top);
            draw_list->AddLine(ImVec2(origin.x + 8, y), ImVec2(end.x - 8, y),
                               IM_COL32(40, 50, 66, 180));
            char label[32];
            std::snprintf(label, sizeof(label), "%.0f", max_speed * t);
            draw_list->AddText(ImVec2(origin.x + 10, y - 14),
                               IM_COL32(100, 115, 138, 255), label);
        }
        draw_list->AddText(ImVec2(origin.x + 10, end.y - 16),
                           IM_COL32(100, 115, 138, 255), "60s");
        draw_list->AddText(ImVec2(end.x - 34, end.y - 16),
                           IM_COL32(100, 115, 138, 255), "now");

        if (samples.empty()) {
            draw_list->AddText(ImVec2(origin.x + 60, origin.y + size.y * 0.5f),
                               IM_COL32(120, 135, 155, 255),
                               "Throughput history appears during a transfer");
            return;
        }

        const double latest = samples.back().timestamp;
        const double window_start = latest - 60.0;
        std::vector<ImVec2> points;
        points.reserve(samples.size());
        for (const dynacopy::SpeedSample& sample : samples) {
            if (sample.timestamp < window_start) {
                continue;
            }
            const float x = static_cast<float>(
                origin.x + 8.0 +
                ((sample.timestamp - window_start) / 60.0) * (size.x - 16.0));
            const float normalized =
                static_cast<float>(sample.mib_per_second / max_speed);
            const float y = graph_bottom - normalized * (graph_bottom - graph_top);
            points.emplace_back(x, y);
        }
        if (points.size() >= 2) {
            draw_list->AddPolyline(points.data(), static_cast<int>(points.size()),
                                   IM_COL32(75, 190, 245, 255), 0, 2.2f);
        } else if (points.size() == 1) {
            draw_list->AddCircleFilled(points.front(), 3.0f,
                                       IM_COL32(75, 190, 245, 255));
        }
    }

    void draw_logs() {
        dynacopy::TransferViewModel& view = controller_.view_model();
        if (ImGui::CollapsingHeader("Details / Log",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
            if (ImGui::Button("Clear log")) {
                view.clear_logs();
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%zu entr%s", view.logs().size(),
                                view.logs().size() == 1 ? "y" : "ies");
            ImGui::BeginChild("log_scroll", ImVec2(0, 220), true);
            for (const dynacopy::LogEntry& entry : view.logs()) {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(log_color(entry.level)),
                                   "[%s]", log_label(entry.level));
                ImGui::SameLine();
                ImGui::TextWrapped("%s", entry.message.c_str());
            }
            if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f) {
                ImGui::SetScrollHereY(1.0f);
            }
            ImGui::EndChild();
        }
    }

    SDL_Window* window_ = nullptr;
    SDL_GLContext gl_context_ = nullptr;
    bool sdl_ready_ = false;
    bool imgui_sdl_ready_ = false;
    bool imgui_gl_ready_ = false;
    bool imgui_context_ = false;

    dynacopy::GuiController controller_;
    dynacopy::gui::IntegrationAgent agent_;
    std::string app_dir_;
    std::string integration_status_text_;
    bool dashboard_mode_ = false;
    bool compact_ = false;
    bool show_setup_ = true;
    int speed_slider_kbps_ = 0;
    char queue_add_buffer_[kPathBuffer] = {0};
    bool collision_popup_open_ = false;
    bool collision_apply_all_ = false;
    dynacopy::CollisionInfo collision_info_;
    bool disk_popup_open_ = false;
    dynacopy::DiskSpaceCheck disk_info_;
    std::uint64_t disk_recheck_available_ = 0;
    char source_list_buffer_[kSourceBuffer] = {0};
    char destination_buffer_[kPathBuffer] = {0};
    char exclude_buffer_[kPatternBuffer] = {0};
    char include_buffer_[kPatternBuffer] = {0};

    DropZone source_zone_;
    DropZone destination_zone_;
    bool dark_theme_ = true;
    bool auto_start_ = false;
    bool focus_destination_ = false;
    bool pending_drop_ = false;
    std::string pending_drop_path_;
    float pending_drop_x_ = 0.0f;
    float pending_drop_y_ = 0.0f;
};

}  // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            std::printf(
                "Usage: dynacopy-gui [options] [sources...]\n"
                "  --mode copy|move|sync|mirror  Transfer mode\n"
                "  --auto-start                  Start immediately when valid\n"
                "  --src <path...>               One or more source paths\n"
                "  --dst <directory>              Destination directory\n"
                "  (legacy: dynacopy-gui <source> <destination>)\n"
                "Without --src/--dst the Control Center dashboard opens.\n"
                "Interactive SDL2 + Dear ImGui front end for DynaCopy.\n");
            return 0;
        }
        if (std::strcmp(argv[i], "--version") == 0) {
            std::printf("DynaCopy GUI %s\n", DYNACOPY_VERSION_STRING);
            return 0;
        }
    }

    GuiApp app;
    if (!app.initialize(argc, argv)) {
        return 1;
    }
    app.start_if_requested();
    return app.run();
}
