#include "input.h"

#include "logger.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace igt {

namespace {

std::string_view Trim(std::string_view s) {
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string_view::npos) return {};
    return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

std::string Upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return s;
}

std::array<std::string, static_cast<size_t>(Hotkey::Count)> KeyNames(const Config& cfg) {
    return {cfg.translate_key, cfg.toggle_key, cfg.mode_key, cfg.interact_key, cfg.clear_key};
}

// Returns 1..24 for "F1".."F24", 0 otherwise.
int FunctionKeyNumber(const std::string& upper) {
    if (upper.size() < 2 || upper.size() > 3 || upper[0] != 'F') return 0;
    const int n = std::atoi(upper.c_str() + 1);
    return (n >= 1 && n <= 24) ? n : 0;
}

} // namespace

#ifdef _WIN32

namespace {

int KeyNameToVk(const std::string& name) {
    const std::string u = Upper(name);
    if (u.size() == 1 && std::isalnum(static_cast<unsigned char>(u[0]))) return u[0];
    if (const int f = FunctionKeyNumber(u)) return VK_F1 + f - 1;
    if (u == "SPACE") return VK_SPACE;
    if (u == "INSERT") return VK_INSERT;
    if (u == "HOME") return VK_HOME;
    if (u == "END") return VK_END;
    if (u == "PAUSE") return VK_PAUSE;
    return 0;
}

bool GameHasFocus() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

} // namespace

InputController::InputController(const Config& cfg) {
    const auto names = KeyNames(cfg);
    for (size_t i = 0; i < kKeys; ++i) vk_[i] = KeyNameToVk(names[i]);
    IGT_LOG_INFO("Win32 hotkeys: translate=%s toggle=%s mode=%s interact=%s clear=%s", names[0].c_str(),
                 names[1].c_str(), names[2].c_str(), names[3].c_str(), names[4].c_str());
}

InputController::~InputController() = default;

InputActions InputController::Poll(const PollRequest& req) {
    InputActions out;
    const bool focused = GameHasFocus();
    for (size_t i = 0; i < kKeys; ++i) {
        const bool down = focused && vk_[i] && (GetAsyncKeyState(vk_[i]) & 0x8000) != 0;
        out.pressed[i] = down && !was_down_[i];
        was_down_[i] = down;
    }

    HWND hwnd = static_cast<HWND>(req.window);
    POINT pt{};
    RECT rc{};
    if (req.mouse && focused && hwnd && GetCursorPos(&pt) && ScreenToClient(hwnd, &pt) && GetClientRect(hwnd, &rc) &&
        rc.right > 0 && rc.bottom > 0) {
        // Map client-area coordinates to back buffer pixels (games often render at a different size).
        const float sx = req.surface_w ? static_cast<float>(req.surface_w) / static_cast<float>(rc.right) : 1.0f;
        const float sy = req.surface_h ? static_cast<float>(req.surface_h) / static_cast<float>(rc.bottom) : 1.0f;
        out.mouse_valid = true;
        out.mouse_x = static_cast<float>(pt.x) * sx;
        out.mouse_y = static_cast<float>(pt.y) * sy;
        out.mouse_left = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    }
    return out;
}

#else // ------------------------------------------------------------------------------- Linux

namespace {

struct X11Api {
    void* (*OpenDisplay)(const char*) = nullptr;
    int (*CloseDisplay)(void*) = nullptr;
    unsigned long (*StringToKeysym)(const char*) = nullptr;
    unsigned char (*KeysymToKeycode)(void*, unsigned long) = nullptr;
    int (*QueryKeymap)(void*, char[32]) = nullptr;
    int (*GetInputFocus)(void*, unsigned long*, int*) = nullptr;
    int (*QueryPointer)(void*, unsigned long, unsigned long*, unsigned long*, int*, int*, int*, int*,
                        unsigned int*) = nullptr;
};
X11Api g_x11;

template <typename Fn>
void LoadSym(void* lib, const char* name, Fn& out) {
    out = reinterpret_cast<Fn>(::dlsym(lib, name));
}

unsigned int ResolveX11Keycode(void* display, const std::string& name) {
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
    for (const std::string& candidate : {name, lower, Upper(name)}) {
        if (const unsigned long sym = g_x11.StringToKeysym(candidate.c_str())) {
            if (const unsigned char kc = g_x11.KeysymToKeycode(display, sym)) return kc;
        }
    }
    return 0;
}

unsigned short KeyNameToEvdev(const std::string& name) {
    static const unsigned short kAlpha[26] = {KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I,
                                              KEY_J, KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R,
                                              KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z};
    static const unsigned short kFn[12] = {KEY_F1, KEY_F2, KEY_F3, KEY_F4,  KEY_F5,  KEY_F6,
                                           KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12};
    const std::string u = Upper(name);
    if (u.size() == 1 && u[0] >= 'A' && u[0] <= 'Z') return kAlpha[u[0] - 'A'];
    if (const int f = FunctionKeyNumber(u); f >= 1 && f <= 12) return kFn[f - 1];
    if (u == "INSERT") return KEY_INSERT;
    if (u == "HOME") return KEY_HOME;
    if (u == "END") return KEY_END;
    return 0;
}

} // namespace

InputController::InputController(const Config& cfg) {
    const auto names = KeyNames(cfg);

    const char* display_name = std::getenv("DISPLAY");
    if (display_name && *display_name) {
        x11_lib_ = ::dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
        if (x11_lib_) {
            LoadSym(x11_lib_, "XOpenDisplay", g_x11.OpenDisplay);
            LoadSym(x11_lib_, "XCloseDisplay", g_x11.CloseDisplay);
            LoadSym(x11_lib_, "XStringToKeysym", g_x11.StringToKeysym);
            LoadSym(x11_lib_, "XKeysymToKeycode", g_x11.KeysymToKeycode);
            LoadSym(x11_lib_, "XQueryKeymap", g_x11.QueryKeymap);
            LoadSym(x11_lib_, "XGetInputFocus", g_x11.GetInputFocus);
            LoadSym(x11_lib_, "XQueryPointer", g_x11.QueryPointer);
        }
        if (g_x11.OpenDisplay && g_x11.QueryKeymap && g_x11.StringToKeysym && g_x11.KeysymToKeycode) {
            x11_display_ = g_x11.OpenDisplay(nullptr);
        }
        if (x11_display_) {
            for (size_t i = 0; i < kKeys; ++i) x11_keycode_[i] = ResolveX11Keycode(x11_display_, names[i]);
            IGT_LOG_INFO("X11 hotkeys enabled on DISPLAY=%s", display_name);
        }
    }

    if (!cfg.control_socket.empty() && cfg.control_socket.size() < sizeof(sockaddr_un::sun_path)) {
        const int fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, cfg.control_socket.c_str(), sizeof(addr.sun_path) - 1);
        ::unlink(cfg.control_socket.c_str());
        if (fd >= 0 && ::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
            ::chmod(cfg.control_socket.c_str(), 0666);
            ctrl_fd_ = fd;
            ctrl_path_ = cfg.control_socket;
            IGT_LOG_INFO("Control socket listening at %s", ctrl_path_.c_str());
        } else {
            IGT_LOG_WARN("Failed to bind control socket %s: %s", cfg.control_socket.c_str(), std::strerror(errno));
            if (fd >= 0) ::close(fd);
        }
    }

    if (cfg.allow_evdev) {
        for (size_t i = 0; i < kKeys; ++i) evdev_code_[i] = KeyNameToEvdev(names[i]);
        if (DIR* dir = ::opendir("/dev/input")) {
            while (const dirent* ent = ::readdir(dir)) {
                if (std::strncmp(ent->d_name, "event", 5) != 0) continue;
                const std::string path = std::string("/dev/input/") + ent->d_name;
                const int efd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
                if (efd >= 0) evdev_fds_.push_back(efd);
            }
            ::closedir(dir);
        }
    }
}

InputController::~InputController() {
    if (x11_display_ && g_x11.CloseDisplay) g_x11.CloseDisplay(x11_display_);
    if (x11_lib_) ::dlclose(x11_lib_);
    if (ctrl_fd_ >= 0) ::close(ctrl_fd_);
    if (!ctrl_path_.empty()) ::unlink(ctrl_path_.c_str());
    for (int fd : evdev_fds_) ::close(fd);
}

InputActions InputController::Poll(const PollRequest& req) {
    InputActions out;

    if (x11_display_) {
        char keys[32] = {};
        g_x11.QueryKeymap(x11_display_, keys);
        for (size_t i = 0; i < kKeys; ++i) {
            const unsigned int kc = x11_keycode_[i];
            const bool down = kc > 0 && kc < 256 && (keys[kc / 8] & (1 << (kc % 8))) != 0;
            out.pressed[i] = down && !was_down_[i];
            was_down_[i] = down;
        }

        unsigned long focus = 0;
        int revert = 0;
        if (req.mouse && g_x11.GetInputFocus && g_x11.QueryPointer &&
            g_x11.GetInputFocus(x11_display_, &focus, &revert) && focus > 1) {
            unsigned long root = 0, child = 0;
            int rx = 0, ry = 0, wx = 0, wy = 0;
            unsigned int mask = 0;
            if (g_x11.QueryPointer(x11_display_, focus, &root, &child, &rx, &ry, &wx, &wy, &mask)) {
                out.mouse_valid = true;
                out.mouse_x = static_cast<float>(wx);
                out.mouse_y = static_cast<float>(wy);
                out.mouse_left = (mask & (1u << 8)) != 0; // Button1Mask
            }
        }
    }

    PollControlSocket(out);
    PollEvdev(out);
    return out;
}

void InputController::PollControlSocket(InputActions& out) {
    if (ctrl_fd_ < 0) return;
    char buf[256];
    ssize_t n = 0;
    while ((n = ::recv(ctrl_fd_, buf, sizeof(buf), 0)) > 0) {
        // One datagram may carry several commands separated by newlines or ';'.
        std::string_view rest(buf, static_cast<size_t>(n));
        while (!rest.empty()) {
            const size_t end = std::min(rest.find_first_of("\n;"), rest.size());
            HandleControlCommand(Trim(rest.substr(0, end)), out);
            rest.remove_prefix(std::min(end + 1, rest.size()));
        }
    }
}

void InputController::HandleControlCommand(std::string_view cmd, InputActions& out) {
    if (cmd.empty()) return;
    const std::string u = Upper(std::string(cmd));
    auto press = [&](Hotkey k) { out.pressed[static_cast<size_t>(k)] = true; };
    if (u == "SCAN" || u == "TRANSLATE" || u == "G") press(Hotkey::Translate);
    else if (u == "TOGGLE" || u == "H") press(Hotkey::Toggle);
    else if (u == "MODE" || u == "M") press(Hotkey::Mode);
    else if (u == "INTERACT" || u == "F8") press(Hotkey::Interact);
    else if (u == "CLEAR" || u == "F9") press(Hotkey::Clear);
    else if (u == "FORCE_SCAN" || u == "FORCE") out.force_scan = true;
    else if (u == "AUTO" || u == "RESUME") out.auto_on = true;
    else if (u == "PAUSE" || u == "STOP") out.auto_off = true;
    else IGT_LOG_WARN("Unknown control command '%s'", u.c_str());
}

void InputController::PollEvdev(InputActions& out) {
    input_event ev{};
    for (int fd : evdev_fds_) {
        while (::read(fd, &ev, sizeof(ev)) == static_cast<ssize_t>(sizeof(ev))) {
            if (ev.type != EV_KEY || ev.value != 1) continue;
            for (size_t i = 0; i < kKeys; ++i) {
                if (evdev_code_[i] && ev.code == evdev_code_[i]) out.pressed[i] = true;
            }
        }
    }
}

#endif

} // namespace igt
