#pragma once

#include <cstdint>
#include <string>

namespace igt {

struct Config {
    std::string server_host = "127.0.0.1";
    uint16_t server_port = 8888;
    std::string translate_key = "G";
    std::string toggle_key = "H";
    std::string font_path;
    float font_size = 32.0f;
    float shadow_radius = 2.0f;
    bool draw_backdrop = true;
    bool stretch_to_box = false;
    bool show_status_badge = true;
    int request_timeout_ms = 60000;
    std::string control_socket;
    std::string log_file;
    bool debug_log = false;
    std::string dump_screenshot_path;
    std::string dump_overlay_path;
    bool allow_evdev = false;
};

Config LoadConfig();
void ParseConfigText(const std::string& text, Config& cfg);

} // namespace igt
