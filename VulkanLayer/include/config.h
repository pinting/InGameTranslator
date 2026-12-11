#pragma once

#include <cstdint>
#include <string>

namespace igt {

enum class GuiMode {
    ImGuiFeed = 0, // Compact Dear ImGui scrolling window automatically printing new text + translations
    Both = 1,      // ImGui feed window + in-place text overlay
    Overlay = 2,   // Classic in-place text overlay only
};

struct Config {
    std::string server_host = "127.0.0.1";
    uint16_t server_port = 8888;

    // Hotkeys
    std::string translate_key = "G";
    std::string toggle_key = "H";
    std::string mode_key = "M";
    std::string interact_key = "F8";
    std::string clear_key = "F9";

    // GUI mode & ImGui live feed window settings
    GuiMode gui_mode = GuiMode::ImGuiFeed;
    bool auto_scan = true;
    int scan_interval_ms = 400;
    float diff_threshold = 3.0f;
    int feed_max_items = 60;
    bool show_source_in_feed = true;
    float window_x = -1.0f; // < 0 means auto bottom-right
    float window_y = -1.0f;
    float window_w = 460.0f;
    float window_h = 240.0f;
    float window_alpha = 0.90f;

    // Transfer & capture optimization
    bool raw_transfer = true; // Zero-copy raw BGR24 transfer (< 0.01ms Python decode)
    uint32_t max_capture_width = 1920;

    // Font & classic overlay appearance
    std::string font_path;
    float font_size = 24.0f;
    float shadow_radius = 2.0f;
    bool draw_backdrop = true;
    bool stretch_to_box = false;
    bool show_status_badge = true;

    int request_timeout_ms = 30000;
    std::string control_socket;
    std::string log_file;
    bool debug_log = false;
    std::string dump_screenshot_path;
    std::string dump_overlay_path;
    bool allow_evdev = false;
};

Config LoadConfig();
void ParseConfigText(const std::string& text, Config& cfg);
const char* GuiModeName(GuiMode mode);

} // namespace igt
