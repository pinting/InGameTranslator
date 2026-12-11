#include "input.h"
#include "logger.h"

#include <algorithm>
#include <cctype>
#include <cstring>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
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

std::string Upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return s;
}

#ifdef _WIN32
int KeyNameToVk(const std::string& name, int fallback) {
    std::string u = Upper(name);
    if (u.size() == 1 && ((u[0] >= 'A' && u[0] <= 'Z') || (u[0] >= '0' && u[0] <= '9'))) {
        return static_cast<int>(u[0]);
    }
    if (u.size() >= 2 && u[0] == 'F') {
        try {
            int fnum = std::stoi(u.substr(1));
            if (fnum >= 1 && fnum <= 24) return VK_F1 + (fnum - 1);
        } catch (...) {}
    }
    if (u == "SPACE") return VK_SPACE;
    if (u == "INSERT") return VK_INSERT;
    if (u == "HOME") return VK_HOME;
    if (u == "END") return VK_END;
    return fallback;
}
#else

using XOpenDisplayFn = void* (*)(const char*);
using XCloseDisplayFn = int (*)(void*);
using XStringToKeysymFn = unsigned long (*)(const char*);
using XKeysymToKeycodeFn = unsigned char (*)(void*, unsigned long);
using XQueryKeymapFn = int (*)(void*, char[32]);
using XGetInputFocusFn = int (*)(void*, unsigned long*, int*);
using XQueryPointerFn = int (*)(void*, unsigned long, unsigned long*, unsigned long*, int*, int*, int*, int*, unsigned int*);

struct X11Api {
    XOpenDisplayFn open_display = nullptr;
    XCloseDisplayFn close_display = nullptr;
    XStringToKeysymFn string_to_keysym = nullptr;
    XKeysymToKeycodeFn keysym_to_keycode = nullptr;
    XQueryKeymapFn query_keymap = nullptr;
    XGetInputFocusFn get_input_focus = nullptr;
    XQueryPointerFn query_pointer = nullptr;
};

X11Api g_x11;

unsigned short KeyNameToEvdev(const std::string& name) {
    std::string u = Upper(name);
    if (u == "F1") return KEY_F1;
    if (u == "F2") return KEY_F2;
    if (u == "F3") return KEY_F3;
    if (u == "F4") return KEY_F4;
    if (u == "F5") return KEY_F5;
    if (u == "F6") return KEY_F6;
    if (u == "F7") return KEY_F7;
    if (u == "F8") return KEY_F8;
    if (u == "F9") return KEY_F9;
    if (u == "F10") return KEY_F10;
    if (u == "F11") return KEY_F11;
    if (u == "F12") return KEY_F12;
    if (u == "INSERT") return KEY_INSERT;
    if (u == "HOME") return KEY_HOME;
    if (u == "END") return KEY_END;
    if (u.size() == 1 && u[0] >= 'A' && u[0] <= 'Z') {
        static const unsigned short kAlphaMap[26] = {
            KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I,
            KEY_J, KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R,
            KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z
        };
        return kAlphaMap[u[0] - 'A'];
    }
    return 0;
}

unsigned int ResolveX11Keycode(void* display, const std::string& key_name) {
    if (!display || !g_x11.string_to_keysym || !g_x11.keysym_to_keycode || key_name.empty()) {
        return 0;
    }
    std::string lower = key_name;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    std::string candidates[3] = {key_name, lower, Upper(key_name)};
    for (const auto& c : candidates) {
        unsigned long sym = g_x11.string_to_keysym(c.c_str());
        if (sym != 0) {
            unsigned char kc = g_x11.keysym_to_keycode(display, sym);
            if (kc != 0) return static_cast<unsigned int>(kc);
        }
    }
    return 0;
}

#endif

} // namespace

InputController::InputController() = default;

InputController::~InputController() {
    Shutdown();
}

void InputController::Init(const Config& cfg) {
    if (initialized_) return;
    cfg_ = cfg;
    initialized_ = true;

#ifdef _WIN32
    translate_vk_ = KeyNameToVk(cfg.translate_key, 'G');
    toggle_vk_ = KeyNameToVk(cfg.toggle_key, 'H');
    mode_vk_ = KeyNameToVk(cfg.mode_key, 'M');
    interact_vk_ = KeyNameToVk(cfg.interact_key, VK_F8);
    clear_vk_ = KeyNameToVk(cfg.clear_key, VK_F9);
    IGT_LOG_INFO("Win32 input initialized (translate=0x%X, toggle=0x%X, mode=0x%X, interact=0x%X, clear=0x%X)",
                 translate_vk_, toggle_vk_, mode_vk_, interact_vk_, clear_vk_);
#else
    const char* display_env = std::getenv("DISPLAY");
    if (display_env && display_env[0] != '\0') {
        x11_lib_ = ::dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
        if (!x11_lib_) x11_lib_ = ::dlopen("libX11.so", RTLD_LAZY | RTLD_LOCAL);
        if (x11_lib_) {
            g_x11.open_display = reinterpret_cast<XOpenDisplayFn>(::dlsym(x11_lib_, "XOpenDisplay"));
            g_x11.close_display = reinterpret_cast<XCloseDisplayFn>(::dlsym(x11_lib_, "XCloseDisplay"));
            g_x11.string_to_keysym = reinterpret_cast<XStringToKeysymFn>(::dlsym(x11_lib_, "XStringToKeysym"));
            g_x11.keysym_to_keycode = reinterpret_cast<XKeysymToKeycodeFn>(::dlsym(x11_lib_, "XKeysymToKeycode"));
            g_x11.query_keymap = reinterpret_cast<XQueryKeymapFn>(::dlsym(x11_lib_, "XQueryKeymap"));
            g_x11.get_input_focus = reinterpret_cast<XGetInputFocusFn>(::dlsym(x11_lib_, "XGetInputFocus"));
            g_x11.query_pointer = reinterpret_cast<XQueryPointerFn>(::dlsym(x11_lib_, "XQueryPointer"));

            if (g_x11.open_display && g_x11.query_keymap) {
                x11_display_ = g_x11.open_display(nullptr);
                if (x11_display_) {
                    translate_keycode_ = ResolveX11Keycode(x11_display_, cfg.translate_key);
                    toggle_keycode_ = ResolveX11Keycode(x11_display_, cfg.toggle_key);
                    mode_keycode_ = ResolveX11Keycode(x11_display_, cfg.mode_key);
                    interact_keycode_ = ResolveX11Keycode(x11_display_, cfg.interact_key);
                    clear_keycode_ = ResolveX11Keycode(x11_display_, cfg.clear_key);
                    IGT_LOG_INFO("X11 hotkey input enabled on DISPLAY=%s (G=%u, H=%u, M=%u, F8=%u, F9=%u)",
                                 display_env, translate_keycode_, toggle_keycode_,
                                 mode_keycode_, interact_keycode_, clear_keycode_);
                }
            }
        }
    }

    if (!cfg.control_socket.empty() && cfg.control_socket.size() < sizeof(sockaddr_un::sun_path)) {
        int fd = ::socket(AF_UNIX, SOCK_DGRAM, 0);
        if (fd >= 0) {
            int flags = ::fcntl(fd, F_GETFL, 0);
            if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);

            struct sockaddr_un addr {};
            addr.sun_family = AF_UNIX;
            std::strncpy(addr.sun_path, cfg.control_socket.c_str(), sizeof(addr.sun_path) - 1);
            ::unlink(cfg.control_socket.c_str());

            if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0) {
                ::chmod(cfg.control_socket.c_str(), 0666);
                ctrl_sock_fd_ = fd;
                ctrl_sock_path_ = cfg.control_socket;
                IGT_LOG_INFO("Control socket listening at %s (commands: scan, force_scan, auto, pause, toggle, mode, interact, clear)",
                             ctrl_sock_path_.c_str());
            } else {
                IGT_LOG_WARN("Failed to bind control socket %s: %s",
                             cfg.control_socket.c_str(), std::strerror(errno));
                ::close(fd);
            }
        }
    }

    if (cfg.allow_evdev) {
        translate_evdev_code_ = KeyNameToEvdev(cfg.translate_key);
        toggle_evdev_code_ = KeyNameToEvdev(cfg.toggle_key);
        mode_evdev_code_ = KeyNameToEvdev(cfg.mode_key);
        interact_evdev_code_ = KeyNameToEvdev(cfg.interact_key);
        clear_evdev_code_ = KeyNameToEvdev(cfg.clear_key);
        DIR* dir = ::opendir("/dev/input");
        if (dir) {
            struct dirent* ent = nullptr;
            while ((ent = ::readdir(dir)) != nullptr) {
                if (std::strncmp(ent->d_name, "event", 5) == 0) {
                    std::string dev_path = std::string("/dev/input/") + ent->d_name;
                    int efd = ::open(dev_path.c_str(), O_RDONLY | O_NONBLOCK);
                    if (efd >= 0) evdev_fds_.push_back(efd);
                }
            }
            ::closedir(dir);
        }
    }
#endif
}

void InputController::Shutdown() {
    if (!initialized_) return;
    initialized_ = false;

#ifndef _WIN32
    if (x11_display_ && g_x11.close_display) {
        g_x11.close_display(x11_display_);
        x11_display_ = nullptr;
    }
    if (x11_lib_) {
        ::dlclose(x11_lib_);
        x11_lib_ = nullptr;
    }
    if (ctrl_sock_fd_ >= 0) {
        ::close(ctrl_sock_fd_);
        ctrl_sock_fd_ = -1;
    }
    if (!ctrl_sock_path_.empty()) {
        ::unlink(ctrl_sock_path_.c_str());
        ctrl_sock_path_.clear();
    }
    for (int efd : evdev_fds_) {
        ::close(efd);
    }
    evdev_fds_.clear();
#endif
}

InputActions InputController::Poll(bool poll_mouse) {
    InputActions actions{};
    if (!initialized_) return actions;

#ifdef _WIN32
    auto edge = [](int vk, bool& prev) -> bool {
        bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        bool fired = down && !prev;
        prev = down;
        return fired;
    };

    actions.trigger_translate = edge(translate_vk_, prev_translate_down_);
    actions.trigger_toggle = edge(toggle_vk_, prev_toggle_down_);
    actions.trigger_mode = edge(mode_vk_, prev_mode_down_);
    actions.trigger_interact = edge(interact_vk_, prev_interact_down_);
    actions.trigger_clear = edge(clear_vk_, prev_clear_down_);

    if (poll_mouse) {
        HWND fg = GetForegroundWindow();
        POINT pt{};
        if (fg && GetCursorPos(&pt) && ScreenToClient(fg, &pt)) {
            actions.mouse_valid = true;
            actions.mouse_x = static_cast<float>(pt.x);
            actions.mouse_y = static_cast<float>(pt.y);
            actions.mouse_left = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        }
    }
#else
    if (x11_display_ && g_x11.query_keymap) {
        char keys[32] = {};
        g_x11.query_keymap(x11_display_, keys);

        auto edge = [&keys](unsigned int kc, bool& prev) -> bool {
            bool down = (kc > 0 && kc < 256) && ((keys[kc / 8] & (1 << (kc % 8))) != 0);
            bool fired = down && !prev;
            prev = down;
            return fired;
        };

        actions.trigger_translate = edge(translate_keycode_, prev_translate_down_);
        actions.trigger_toggle = edge(toggle_keycode_, prev_toggle_down_);
        actions.trigger_mode = edge(mode_keycode_, prev_mode_down_);
        actions.trigger_interact = edge(interact_keycode_, prev_interact_down_);
        actions.trigger_clear = edge(clear_keycode_, prev_clear_down_);

        if (poll_mouse && g_x11.get_input_focus && g_x11.query_pointer) {
            unsigned long focus_win = 0;
            int revert = 0;
            g_x11.get_input_focus(x11_display_, &focus_win, &revert);
            if (focus_win > 1) {
                unsigned long root = 0, child = 0;
                int rx = 0, ry = 0, wx = 0, wy = 0;
                unsigned int mask = 0;
                if (g_x11.query_pointer(x11_display_, focus_win, &root, &child, &rx, &ry, &wx, &wy, &mask)) {
                    actions.mouse_valid = true;
                    actions.mouse_x = static_cast<float>(wx);
                    actions.mouse_y = static_cast<float>(wy);
                    actions.mouse_left = (mask & (1u << 8)) != 0; // Button1Mask
                }
            }
        }
    }

    if (ctrl_sock_fd_ >= 0) {
        char buf[128];
        for (;;) {
            ssize_t n = ::recv(ctrl_sock_fd_, buf, sizeof(buf) - 1, 0);
            if (n <= 0) break;
            buf[n] = '\0';
            std::string cmd(buf, static_cast<size_t>(n));
            while (!cmd.empty() && (cmd.back() == '\n' || cmd.back() == '\r' || cmd.back() == ' ')) {
                cmd.pop_back();
            }
            std::string u = Upper(cmd);
            if (u == "SCAN" || u == "TRANSLATE" || u == "G") {
                actions.trigger_translate = true;
            } else if (u == "FORCE_SCAN" || u == "FORCE") {
                actions.trigger_force_scan = true;
            } else if (u == "TOGGLE" || u == "H") {
                actions.trigger_toggle = true;
            } else if (u == "CLEAR" || u == "F9") {
                actions.trigger_clear = true;
            } else if (u == "MODE" || u == "M") {
                actions.trigger_mode = true;
            } else if (u == "INTERACT" || u == "F8") {
                actions.trigger_interact = true;
            } else if (u == "AUTO" || u == "RESUME") {
                actions.set_auto_on = true;
            } else if (u == "PAUSE" || u == "STOP") {
                actions.set_auto_off = true;
            }
        }
    }

    for (int efd : evdev_fds_) {
        struct input_event ev {};
        while (::read(efd, &ev, sizeof(ev)) == sizeof(ev)) {
            if (ev.type == EV_KEY && ev.value == 1) {
                if (translate_evdev_code_ && ev.code == translate_evdev_code_) actions.trigger_translate = true;
                else if (toggle_evdev_code_ && ev.code == toggle_evdev_code_) actions.trigger_toggle = true;
                else if (mode_evdev_code_ && ev.code == mode_evdev_code_) actions.trigger_mode = true;
                else if (interact_evdev_code_ && ev.code == interact_evdev_code_) actions.trigger_interact = true;
                else if (clear_evdev_code_ && ev.code == clear_evdev_code_) actions.trigger_clear = true;
            }
        }
    }
#endif

    return actions;
}

} // namespace igt
