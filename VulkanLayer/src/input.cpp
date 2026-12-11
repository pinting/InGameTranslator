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

// Minimal X11 function pointer types (avoids hard-linking libX11.so)
using XOpenDisplayFn = void* (*)(const char*);
using XCloseDisplayFn = int (*)(void*);
using XStringToKeysymFn = unsigned long (*)(const char*);
using XKeysymToKeycodeFn = unsigned char (*)(void*, unsigned long);
using XQueryKeymapFn = int (*)(void*, char[32]);

struct X11Api {
    XOpenDisplayFn open_display = nullptr;
    XCloseDisplayFn close_display = nullptr;
    XStringToKeysymFn string_to_keysym = nullptr;
    XKeysymToKeycodeFn keysym_to_keycode = nullptr;
    XQueryKeymapFn query_keymap = nullptr;
};

X11Api g_x11;

unsigned short KeyNameToEvdev(const std::string& name) {
    std::string u = Upper(name);
    if (u == "G") return KEY_G;
    if (u == "H") return KEY_H;
    if (u == "T") return KEY_T;
    if (u == "Y") return KEY_Y;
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
    // Try exact name, lowercase (for single letters like 'g'), and uppercase
    std::string candidates[3] = {key_name, key_name, Upper(key_name)};
    std::transform(candidates[1].begin(), candidates[1].end(), candidates[1].begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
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
    IGT_LOG_INFO("Win32 input initialized: translate=0x%X, toggle=0x%X", translate_vk_, toggle_vk_);
#else
    // 1. Dynamically load libX11 if DISPLAY is available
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

            if (g_x11.open_display && g_x11.query_keymap) {
                x11_display_ = g_x11.open_display(nullptr);
                if (x11_display_) {
                    translate_keycode_ = ResolveX11Keycode(x11_display_, cfg.translate_key);
                    toggle_keycode_ = ResolveX11Keycode(x11_display_, cfg.toggle_key);
                    IGT_LOG_INFO("X11 hotkey input enabled on DISPLAY=%s (translate '%s'->kc=%u, toggle '%s'->kc=%u)",
                                 display_env, cfg.translate_key.c_str(), translate_keycode_,
                                 cfg.toggle_key.c_str(), toggle_keycode_);
                }
            }
        }
    }

    // 2. Unix datagram control socket (universal: Wayland, X11, Steam Deck, headless testing)
    if (!cfg.control_socket.empty() && cfg.control_socket.size() < sizeof(sockaddr_un::sun_path)) {
        int fd = ::socket(AF_UNIX, SOCK_DGRAM, 0);
        if (fd >= 0) {
            int flags = ::fcntl(fd, F_GETFL, 0);
            if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);

            struct sockaddr_un addr {};
            addr.sun_family = AF_UNIX;
            std::strncpy(addr.sun_path, cfg.control_socket.c_str(), sizeof(addr.sun_path) - 1);

            // Clean up stale socket file if present
            ::unlink(cfg.control_socket.c_str());

            if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0) {
                ::chmod(cfg.control_socket.c_str(), 0666);
                ctrl_sock_fd_ = fd;
                ctrl_sock_path_ = cfg.control_socket;
                IGT_LOG_INFO("Control socket listening at %s (commands: scan, toggle, clear)",
                             ctrl_sock_path_.c_str());
            } else {
                IGT_LOG_WARN("Failed to bind control socket %s: %s",
                             cfg.control_socket.c_str(), std::strerror(errno));
                ::close(fd);
            }
        }
    }

    // 3. Optional Linux evdev keyboard polling (for pure Wayland if user is in 'input' group)
    if (cfg.allow_evdev) {
        translate_evdev_code_ = KeyNameToEvdev(cfg.translate_key);
        toggle_evdev_code_ = KeyNameToEvdev(cfg.toggle_key);
        DIR* dir = ::opendir("/dev/input");
        if (dir) {
            struct dirent* ent = nullptr;
            while ((ent = ::readdir(dir)) != nullptr) {
                if (std::strncmp(ent->d_name, "event", 5) == 0) {
                    std::string dev_path = std::string("/dev/input/") + ent->d_name;
                    int efd = ::open(dev_path.c_str(), O_RDONLY | O_NONBLOCK);
                    if (efd >= 0) {
                        evdev_fds_.push_back(efd);
                    }
                }
            }
            ::closedir(dir);
            if (!evdev_fds_.empty()) {
                IGT_LOG_INFO("Opened %zu evdev input devices", evdev_fds_.size());
            }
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

InputActions InputController::Poll() {
    InputActions actions{};
    if (!initialized_) return actions;

#ifdef _WIN32
    bool t_down = (GetAsyncKeyState(translate_vk_) & 0x8000) != 0;
    bool h_down = (GetAsyncKeyState(toggle_vk_) & 0x8000) != 0;

    if (t_down && !prev_translate_down_) actions.trigger_translate = true;
    if (h_down && !prev_toggle_down_) actions.trigger_toggle = true;

    prev_translate_down_ = t_down;
    prev_toggle_down_ = h_down;
#else
    // 1. Poll X11 keymap
    if (x11_display_ && g_x11.query_keymap) {
        char keys[32] = {};
        g_x11.query_keymap(x11_display_, keys);

        auto is_down = [&keys](unsigned int kc) -> bool {
            if (kc == 0 || kc >= 256) return false;
            return (keys[kc / 8] & (1 << (kc % 8))) != 0;
        };

        bool t_down = is_down(translate_keycode_);
        bool h_down = is_down(toggle_keycode_);

        if (t_down && !prev_translate_down_) actions.trigger_translate = true;
        if (h_down && !prev_toggle_down_) actions.trigger_toggle = true;

        prev_translate_down_ = t_down;
        prev_toggle_down_ = h_down;
    }

    // 2. Drain non-blocking Unix control socket messages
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
            } else if (u == "TOGGLE" || u == "H") {
                actions.trigger_toggle = true;
            } else if (u == "CLEAR") {
                actions.trigger_clear = true;
            }
        }
    }

    // 3. Drain optional evdev events
    for (int efd : evdev_fds_) {
        struct input_event ev {};
        while (::read(efd, &ev, sizeof(ev)) == sizeof(ev)) {
            if (ev.type == EV_KEY && ev.value == 1) {
                if (translate_evdev_code_ && ev.code == translate_evdev_code_) {
                    actions.trigger_translate = true;
                } else if (toggle_evdev_code_ && ev.code == toggle_evdev_code_) {
                    actions.trigger_toggle = true;
                }
            }
        }
    }
#endif

    return actions;
}

} // namespace igt
