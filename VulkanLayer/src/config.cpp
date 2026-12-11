#include "config.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace igt {

namespace {

std::string Trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string ToLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool ParseBool(const std::string& v, bool fallback) {
    std::string lv = ToLower(Trim(v));
    if (lv == "1" || lv == "true" || lv == "yes" || lv == "on") return true;
    if (lv == "0" || lv == "false" || lv == "no" || lv == "off") return false;
    return fallback;
}

GuiMode ParseGuiMode(const std::string& v, GuiMode fallback) {
    std::string lv = ToLower(Trim(v));
    if (lv == "imgui" || lv == "imgui_feed" || lv == "feed" || lv == "window") return GuiMode::ImGuiFeed;
    if (lv == "both" || lv == "all") return GuiMode::Both;
    if (lv == "overlay" || lv == "inplace" || lv == "classic") return GuiMode::Overlay;
    return fallback;
}

void ApplyKeyValue(const std::string& raw_key, const std::string& raw_val, Config& cfg) {
    std::string key = ToLower(Trim(raw_key));
    std::string val = Trim(raw_val);
    if (key.empty()) return;

    if (key == "host" || key == "server_host") {
        if (!val.empty()) cfg.server_host = val;
    } else if (key == "port" || key == "server_port") {
        try {
            int p = std::stoi(val);
            if (p > 0 && p <= 65535) cfg.server_port = static_cast<uint16_t>(p);
        } catch (...) {}
    } else if (key == "translate_key" || key == "key") {
        if (!val.empty()) cfg.translate_key = val;
    } else if (key == "toggle_key" || key == "helper_key") {
        if (!val.empty()) cfg.toggle_key = val;
    } else if (key == "mode_key") {
        if (!val.empty()) cfg.mode_key = val;
    } else if (key == "interact_key") {
        if (!val.empty()) cfg.interact_key = val;
    } else if (key == "clear_key") {
        if (!val.empty()) cfg.clear_key = val;
    } else if (key == "gui_mode" || key == "mode") {
        cfg.gui_mode = ParseGuiMode(val, cfg.gui_mode);
    } else if (key == "auto_scan" || key == "auto") {
        cfg.auto_scan = ParseBool(val, cfg.auto_scan);
    } else if (key == "scan_interval_ms" || key == "interval_ms") {
        try {
            int ms = std::stoi(val);
            if (ms >= 50 && ms <= 30000) cfg.scan_interval_ms = ms;
        } catch (...) {}
    } else if (key == "diff_threshold") {
        try {
            float d = std::stof(val);
            if (d >= 0.0f && d <= 255.0f) cfg.diff_threshold = d;
        } catch (...) {}
    } else if (key == "feed_max_items" || key == "max_items") {
        try {
            int n = std::stoi(val);
            if (n >= 5 && n <= 500) cfg.feed_max_items = n;
        } catch (...) {}
    } else if (key == "show_source_in_feed" || key == "show_source") {
        cfg.show_source_in_feed = ParseBool(val, cfg.show_source_in_feed);
    } else if (key == "window_x") {
        try { cfg.window_x = std::stof(val); } catch (...) {}
    } else if (key == "window_y") {
        try { cfg.window_y = std::stof(val); } catch (...) {}
    } else if (key == "window_w") {
        try {
            float w = std::stof(val);
            if (w >= 180.0f && w <= 2400.0f) cfg.window_w = w;
        } catch (...) {}
    } else if (key == "window_h") {
        try {
            float h = std::stof(val);
            if (h >= 100.0f && h <= 1600.0f) cfg.window_h = h;
        } catch (...) {}
    } else if (key == "window_alpha") {
        try {
            float a = std::stof(val);
            if (a >= 0.1f && a <= 1.0f) cfg.window_alpha = a;
        } catch (...) {}
    } else if (key == "raw_transfer") {
        cfg.raw_transfer = ParseBool(val, cfg.raw_transfer);
    } else if (key == "max_capture_width") {
        try {
            int w = std::stoi(val);
            if (w >= 320 && w <= 7680) cfg.max_capture_width = static_cast<uint32_t>(w);
        } catch (...) {}
    } else if (key == "font" || key == "font_path") {
        cfg.font_path = val;
    } else if (key == "font_size") {
        try {
            float fs = std::stof(val);
            if (fs >= 8.0f && fs <= 128.0f) cfg.font_size = fs;
        } catch (...) {}
    } else if (key == "shadow_radius") {
        try {
            float sr = std::stof(val);
            if (sr >= 0.0f && sr <= 16.0f) cfg.shadow_radius = sr;
        } catch (...) {}
    } else if (key == "backdrop" || key == "draw_backdrop") {
        cfg.draw_backdrop = ParseBool(val, cfg.draw_backdrop);
    } else if (key == "stretch" || key == "stretch_to_box") {
        cfg.stretch_to_box = ParseBool(val, cfg.stretch_to_box);
    } else if (key == "status_badge" || key == "show_status_badge") {
        cfg.show_status_badge = ParseBool(val, cfg.show_status_badge);
    } else if (key == "timeout_ms" || key == "request_timeout_ms") {
        try {
            int t = std::stoi(val);
            if (t >= 1000 && t <= 600000) cfg.request_timeout_ms = t;
        } catch (...) {}
    } else if (key == "control_socket") {
        cfg.control_socket = val;
    } else if (key == "log_file") {
        cfg.log_file = val;
    } else if (key == "debug" || key == "debug_log") {
        cfg.debug_log = ParseBool(val, cfg.debug_log);
    } else if (key == "dump_screenshot") {
        cfg.dump_screenshot_path = val;
    } else if (key == "dump_overlay") {
        cfg.dump_overlay_path = val;
    } else if (key == "allow_evdev") {
        cfg.allow_evdev = ParseBool(val, cfg.allow_evdev);
    }
}

const char* GetEnvNonEmpty(const char* name) {
    const char* v = std::getenv(name);
    if (v && v[0] != '\0') return v;
    return nullptr;
}

} // namespace

const char* GuiModeName(GuiMode mode) {
    switch (mode) {
        case GuiMode::ImGuiFeed: return "ImGui Feed";
        case GuiMode::Both:      return "Feed+Overlay";
        case GuiMode::Overlay:   return "Overlay";
    }
    return "ImGui Feed";
}

void ParseConfigText(const std::string& text, Config& cfg) {
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        size_t hash_pos = line.find_first_of("#;");
        if (hash_pos != std::string::npos) {
            line = line.substr(0, hash_pos);
        }
        line = Trim(line);
        if (line.empty()) continue;
        if (line.front() == '[' && line.back() == ']') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        ApplyKeyValue(line.substr(0, eq), line.substr(eq + 1), cfg);
    }
}

Config LoadConfig() {
    Config cfg;

#ifndef _WIN32
    cfg.control_socket = "/tmp/ingame_translator.sock";
#endif

    std::string config_path;
    if (const char* env_cfg = GetEnvNonEmpty("INGAME_TRANSLATOR_CONFIG")) {
        config_path = env_cfg;
    } else {
#ifdef _WIN32
        if (const char* appdata = GetEnvNonEmpty("APPDATA")) {
            config_path = std::string(appdata) + "\\InGameTranslator\\config.ini";
        }
#else
        if (const char* xdg = GetEnvNonEmpty("XDG_CONFIG_HOME")) {
            config_path = std::string(xdg) + "/ingame-translator/config.ini";
        } else if (const char* home = GetEnvNonEmpty("HOME")) {
            config_path = std::string(home) + "/.config/ingame-translator/config.ini";
        }
#endif
    }

    if (!config_path.empty()) {
        std::ifstream ifs(config_path);
        if (ifs.is_open()) {
            std::ostringstream oss;
            oss << ifs.rdbuf();
            ParseConfigText(oss.str(), cfg);
        }
    }

    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_HOST")) cfg.server_host = v;
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_PORT")) ApplyKeyValue("port", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_KEY")) cfg.translate_key = v;
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_TOGGLE_KEY")) cfg.toggle_key = v;
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_MODE_KEY")) cfg.mode_key = v;
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_INTERACT_KEY")) cfg.interact_key = v;
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_CLEAR_KEY")) cfg.clear_key = v;
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_GUI_MODE")) ApplyKeyValue("gui_mode", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_AUTO_SCAN")) ApplyKeyValue("auto_scan", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_INTERVAL_MS")) ApplyKeyValue("scan_interval_ms", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_DIFF_THRESHOLD")) ApplyKeyValue("diff_threshold", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_MAX_ITEMS")) ApplyKeyValue("feed_max_items", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_SHOW_SOURCE")) ApplyKeyValue("show_source", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_WIN_X")) ApplyKeyValue("window_x", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_WIN_Y")) ApplyKeyValue("window_y", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_WIN_W")) ApplyKeyValue("window_w", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_WIN_H")) ApplyKeyValue("window_h", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_WIN_ALPHA")) ApplyKeyValue("window_alpha", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_RAW_TRANSFER")) ApplyKeyValue("raw_transfer", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_MAX_CAPTURE_WIDTH")) ApplyKeyValue("max_capture_width", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_FONT")) cfg.font_path = v;
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_FONT_SIZE")) ApplyKeyValue("font_size", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_SHADOW_RADIUS")) ApplyKeyValue("shadow_radius", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_BACKDROP")) ApplyKeyValue("backdrop", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_STRETCH")) ApplyKeyValue("stretch", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_STATUS_BADGE")) ApplyKeyValue("status_badge", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_TIMEOUT_MS")) ApplyKeyValue("timeout_ms", v, cfg);
    if (const char* v = std::getenv("INGAME_TRANSLATOR_CONTROL_SOCKET")) cfg.control_socket = v;
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_LOG_FILE")) cfg.log_file = v;
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_DEBUG")) ApplyKeyValue("debug", v, cfg);
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_DUMP_SCREENSHOT")) cfg.dump_screenshot_path = v;
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_DUMP_OVERLAY")) cfg.dump_overlay_path = v;
    if (const char* v = GetEnvNonEmpty("INGAME_TRANSLATOR_EVDEV")) ApplyKeyValue("allow_evdev", v, cfg);

    return cfg;
}

} // namespace igt
