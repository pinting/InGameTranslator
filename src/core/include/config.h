#pragma once

#include <cstdint>
#include <string>

namespace igt {

enum class GuiMode {
    Feed = 0,    // Compact Dear ImGui window that prints new text + translations
    Both = 1,    // Feed window + in-place overlay
    Overlay = 2, // In-place overlay only
};

const char* GuiModeName(GuiMode mode);
GuiMode NextGuiMode(GuiMode mode);

struct Config {
    // Translation server
    std::string server_host = "127.0.0.1";
    uint16_t server_port = 8888;
    int request_timeout_ms = 30000;

    // Hotkeys
    std::string translate_key = "G";
    std::string toggle_key = "H";
    std::string mode_key = "M";
    std::string interact_key = "F8";
    std::string clear_key = "F9";

    // Scanning
    GuiMode gui_mode = GuiMode::Feed;
    bool auto_scan = true;
    int scan_interval_ms = 400;
    float diff_threshold = 3.0f;       // mean luma delta (0..255) below which a frame is skipped
    uint32_t max_capture_width = 1920; // frames are downscaled to this width before upload

    // Feed window
    int feed_max_items = 60;
    bool show_source_in_feed = true;
    float window_x = -1.0f; // < 0 means bottom-right corner
    float window_y = -1.0f;
    float window_w = 460.0f;
    float window_h = 240.0f;
    float window_alpha = 0.90f;

    // Appearance
    std::string font_path;            // empty: discover a system font
    std::string font_glyphs = "latin"; // latin | cyrillic | chinese | japanese | korean | all
    float font_size = 18.0f;
    bool draw_backdrop = true;
    bool show_status_badge = true;

    // Diagnostics & control
    std::string control_socket; // Linux: UNIX datagram socket for igt-ctl
    std::string log_file;
    bool debug_log = false;
    std::string dump_screenshot_path; // writes the first captured frame as BMP
    std::string dump_overlay_path;    // Vulkan only: writes one frame with the overlay as BMP
    bool allow_evdev = false;
};

// Defaults <- config.ini (INGAME_TRANSLATOR_CONFIG or the per-user path) <- INGAME_TRANSLATOR_* env.
Config LoadConfig();

// Applies "key = value" lines (INI sections and #/; comments are ignored).
void ParseConfigText(const std::string& text, Config& cfg);

} // namespace igt
