#pragma once

#include <cstdint>
#include <optional>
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

    // Hotkey
    std::string mode_key = "M";

    // Scanning
    GuiMode gui_mode = GuiMode::Feed;
    bool auto_scan = true;
    int scan_interval_ms = 400;
    float diff_threshold = 3.0f;       // mean luma delta (0..255) below which a frame is skipped
    uint32_t max_capture_width = 1920; // frames are downscaled to this width before upload

    // Feed window
    int feed_max_items = 60;
    bool show_source_in_feed = true;
    float window_w = 460.0f;
    float window_h = 480.0f;
    float window_alpha = 0.90f;

    // Panel colour (0xRRGGBB); every UI colour is derived from it. "Name.exe = #rrggbb" lines
    // override it for the game running in that executable.
    uint32_t color = 0x4775AD;
    std::optional<uint32_t> exe_color;
    std::string exe_name; // of the running game
    uint32_t PanelColor() const { return exe_color.value_or(color); }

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

// Defaults <- igt_overlay.ini next to the client library <- config.ini (INGAME_TRANSLATOR_CONFIG
// or the per-user path) <- INGAME_TRANSLATOR_* env.
Config LoadConfig();

// Applies "key = value" lines (INI sections and #/; comments are ignored).
void ParseConfigText(const std::string& text, Config& cfg);

} // namespace igt
