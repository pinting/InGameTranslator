#include "config.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <sstream>
#include <vector>

namespace igt {

namespace {

std::string Trim(const std::string& s) {
    const auto first = std::find_if_not(s.begin(), s.end(), [](unsigned char c) { return std::isspace(c); });
    const auto last = std::find_if_not(s.rbegin(), s.rend(), [](unsigned char c) { return std::isspace(c); }).base();
    return first < last ? std::string(first, last) : std::string();
}

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool ParseBool(const std::string& v, bool& out) {
    const std::string lv = Lower(v);
    if (lv == "1" || lv == "true" || lv == "yes" || lv == "on") return out = true, true;
    if (lv == "0" || lv == "false" || lv == "no" || lv == "off") return out = false, true;
    return false;
}

template <typename T>
bool ParseNumber(const std::string& v, T& out) {
    std::istringstream iss(v);
    iss >> out;
    return !iss.fail();
}

using Setter = std::function<void(Config&, const std::string&)>;

// --- Typed setters: invalid or out-of-range values keep the previous value ---

Setter Text(std::string Config::*field, bool allow_empty = true) {
    return [=](Config& c, const std::string& v) {
        if (allow_empty || !v.empty()) c.*field = v;
    };
}

Setter Flag(bool Config::*field) {
    return [=](Config& c, const std::string& v) { ParseBool(v, c.*field); };
}

template <typename T>
Setter Ranged(T Config::*field, double lo, double hi) {
    return [=](Config& c, const std::string& v) {
        double d = 0.0;
        if (ParseNumber(v, d) && d >= lo && d <= hi) c.*field = static_cast<T>(d);
    };
}

Setter Unbounded(float Config::*field) {
    return [=](Config& c, const std::string& v) {
        float f = 0.0f;
        if (ParseNumber(v, f)) c.*field = f;
    };
}

Setter Mode() {
    return [](Config& c, const std::string& v) {
        const std::string lv = Lower(v);
        if (lv == "feed" || lv == "imgui" || lv == "imgui_feed" || lv == "window") c.gui_mode = GuiMode::Feed;
        else if (lv == "both" || lv == "all") c.gui_mode = GuiMode::Both;
        else if (lv == "overlay" || lv == "inplace" || lv == "classic") c.gui_mode = GuiMode::Overlay;
    };
}

struct Option {
    std::vector<const char*> keys; // config.ini keys (first is canonical)
    const char* env;               // INGAME_TRANSLATOR_<env>
    Setter apply;
};

const std::vector<Option>& Options() {
    static const std::vector<Option> options = {
        {{"server_host", "host"}, "HOST", Text(&Config::server_host, false)},
        {{"server_port", "port"}, "PORT", Ranged(&Config::server_port, 1, 65535)},
        {{"request_timeout_ms", "timeout_ms"}, "TIMEOUT_MS", Ranged(&Config::request_timeout_ms, 1000, 600000)},
        {{"translate_key", "key"}, "KEY", Text(&Config::translate_key, false)},
        {{"toggle_key", "helper_key"}, "TOGGLE_KEY", Text(&Config::toggle_key, false)},
        {{"mode_key"}, "MODE_KEY", Text(&Config::mode_key, false)},
        {{"interact_key"}, "INTERACT_KEY", Text(&Config::interact_key, false)},
        {{"clear_key"}, "CLEAR_KEY", Text(&Config::clear_key, false)},
        {{"gui_mode", "mode"}, "GUI_MODE", Mode()},
        {{"auto_scan", "auto"}, "AUTO_SCAN", Flag(&Config::auto_scan)},
        {{"scan_interval_ms", "interval_ms"}, "INTERVAL_MS", Ranged(&Config::scan_interval_ms, 50, 30000)},
        {{"diff_threshold"}, "DIFF_THRESHOLD", Ranged(&Config::diff_threshold, 0, 255)},
        {{"max_capture_width"}, "MAX_CAPTURE_WIDTH", Ranged(&Config::max_capture_width, 320, 7680)},
        {{"feed_max_items", "max_items"}, "MAX_ITEMS", Ranged(&Config::feed_max_items, 5, 500)},
        {{"show_source_in_feed", "show_source"}, "SHOW_SOURCE", Flag(&Config::show_source_in_feed)},
        {{"window_x"}, "WIN_X", Unbounded(&Config::window_x)},
        {{"window_y"}, "WIN_Y", Unbounded(&Config::window_y)},
        {{"window_w"}, "WIN_W", Ranged(&Config::window_w, 180, 2400)},
        {{"window_h"}, "WIN_H", Ranged(&Config::window_h, 100, 1600)},
        {{"window_alpha"}, "WIN_ALPHA", Ranged(&Config::window_alpha, 0.1, 1.0)},
        {{"font_path", "font"}, "FONT", Text(&Config::font_path)},
        {{"font_glyphs"}, "FONT_GLYPHS", Text(&Config::font_glyphs, false)},
        {{"font_size"}, "FONT_SIZE", Ranged(&Config::font_size, 8, 128)},
        {{"draw_backdrop", "backdrop"}, "BACKDROP", Flag(&Config::draw_backdrop)},
        {{"show_status_badge", "status_badge"}, "STATUS_BADGE", Flag(&Config::show_status_badge)},
        {{"control_socket"}, "CONTROL_SOCKET", Text(&Config::control_socket)},
        {{"log_file"}, "LOG_FILE", Text(&Config::log_file)},
        {{"debug_log", "debug"}, "DEBUG", Flag(&Config::debug_log)},
        {{"dump_screenshot"}, "DUMP_SCREENSHOT", Text(&Config::dump_screenshot_path)},
        {{"dump_overlay"}, "DUMP_OVERLAY", Text(&Config::dump_overlay_path)},
        {{"allow_evdev"}, "EVDEV", Flag(&Config::allow_evdev)},
    };
    return options;
}

void ApplyKeyValue(const std::string& raw_key, const std::string& value, Config& cfg) {
    const std::string key = Lower(Trim(raw_key));
    for (const Option& opt : Options()) {
        for (const char* k : opt.keys) {
            if (key == k) {
                opt.apply(cfg, Trim(value));
                return;
            }
        }
    }
}

const char* GetEnv(const char* name) {
    const char* v = std::getenv(name);
    return (v && *v) ? v : nullptr;
}

std::string DefaultConfigPath() {
    if (const char* path = GetEnv("INGAME_TRANSLATOR_CONFIG")) return path;
#ifdef _WIN32
    if (const char* appdata = GetEnv("APPDATA")) return std::string(appdata) + "\\InGameTranslator\\config.ini";
#else
    if (const char* xdg = GetEnv("XDG_CONFIG_HOME")) return std::string(xdg) + "/ingame-translator/config.ini";
    if (const char* home = GetEnv("HOME")) return std::string(home) + "/.config/ingame-translator/config.ini";
#endif
    return {};
}

} // namespace

const char* GuiModeName(GuiMode mode) {
    switch (mode) {
        case GuiMode::Feed: return "Feed";
        case GuiMode::Both: return "Feed+Overlay";
        case GuiMode::Overlay: return "Overlay";
    }
    return "Feed";
}

GuiMode NextGuiMode(GuiMode mode) {
    return static_cast<GuiMode>((static_cast<int>(mode) + 1) % 3);
}

void ParseConfigText(const std::string& text, Config& cfg) {
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        line = Trim(line.substr(0, line.find_first_of("#;")));
        const size_t eq = line.find('=');
        if (line.empty() || line.front() == '[' || eq == std::string::npos) continue;
        ApplyKeyValue(line.substr(0, eq), line.substr(eq + 1), cfg);
    }
}

Config LoadConfig() {
    Config cfg;
#ifndef _WIN32
    cfg.control_socket = "/tmp/ingame_translator.sock";
#endif

    const std::string path = DefaultConfigPath();
    if (std::ifstream ifs{path}; !path.empty() && ifs) {
        std::ostringstream oss;
        oss << ifs.rdbuf();
        ParseConfigText(oss.str(), cfg);
    }

    for (const Option& opt : Options()) {
        const std::string env_name = std::string("INGAME_TRANSLATOR_") + opt.env;
        const char* v = std::getenv(env_name.c_str());
        if (!v) continue;
        // Empty values are ignored, except that an empty control socket disables it.
        if (*v) opt.apply(cfg, v);
        else if (std::string(opt.env) == "CONTROL_SOCKET") cfg.control_socket.clear();
    }
    return cfg;
}

} // namespace igt
