#include "platform/linux/linux_platform.h"

#include "core/qpc_clock.h"
#include "pacing/frame_pacer.h"

#include <dlfcn.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace ofg {

namespace {

std::atomic<bool> g_linux_sig_stop{false};
WakeSignal* g_linux_sig_wake = nullptr;

void linux_signal_handler(int) {
    g_linux_sig_stop.store(true);
    if (g_linux_sig_wake) {
        g_linux_sig_wake->signal();
    }
}

std::string to_lower_str(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string trim_str(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

const char* quality_str(QualityPreset q) {
    switch (q) {
    case QualityPreset::Quality: return "Quality";
    case QualityPreset::Balanced: return "Balanced";
    case QualityPreset::Performance: return "Performance";
    default: return "Auto";
    }
}

std::string query_cpu_brand_linux() {
    std::ifstream ifs("/proc/cpuinfo");
    std::string line;
    while (std::getline(ifs, line)) {
        if (line.rfind("model name", 0) == 0 || line.rfind("Model", 0) == 0) {
            const size_t colon = line.find(':');
            if (colon != std::string::npos) {
                std::string val = trim_str(line.substr(colon + 1));
                if (!val.empty()) return val;
            }
        }
    }
    return "Linux CPU";
}

uint32_t query_logical_cores_linux() {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return static_cast<uint32_t>(n > 0 ? n : 1L);
}

std::string read_proc_comm(int32_t pid) {
    if (pid <= 0) return {};
    std::ifstream ifs("/proc/" + std::to_string(pid) + "/comm");
    std::string line;
    if (std::getline(ifs, line)) {
        return trim_str(line);
    }
    return {};
}

bool is_excluded_linux_exe(const std::string& exe) {
    const std::string low = to_lower_str(exe);
    static constexpr const char* kEx[] = {
        "openframegen", "open-framegen", "ofg-bench",
        "gnome-shell", "kwin_x11", "kwin_wayland", "plasmashell",
        "xfwm4", "mutter", "weston", "sway", "wayfire",
    };
    for (const char* x : kEx) {
        if (low == x) return true;
    }
    return false;
}

double percentile_vec(std::vector<double> vals, double frac) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    size_t idx = static_cast<size_t>(frac * static_cast<double>(vals.size() - 1));
    idx = std::min(idx, vals.size() - 1);
    return vals[idx];
}

double median_vec(std::vector<double> vals) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    return vals[vals.size() / 2];
}

std::vector<uint8_t> make_probe_frame(uint32_t w, uint32_t h, int frame_idx) {
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4u, 28u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            px[idx + 0] = 24;
            px[idx + 1] = 32;
            px[idx + 2] = 48;
            px[idx + 3] = 255;
        }
    }
    const uint32_t bar_x0 = static_cast<uint32_t>((frame_idx * 10) % std::max(64u, w - 48u));
    const uint32_t bar_x1 = std::min(w, bar_x0 + 40u);
    for (uint32_t y = h / 4; y < (h * 3) / 4; ++y) {
        for (uint32_t x = bar_x0; x < bar_x1; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            px[idx + 0] = 240;
            px[idx + 1] = 120;
            px[idx + 2] = 40;
            px[idx + 3] = 255;
        }
    }
    for (uint32_t y = 16; y < 34 && y < h; ++y) {
        for (uint32_t x = 16; x < 96 && x < w; ++x) {
            if (y < 18 || y >= 32 || x < 18 || x >= 94) {
                const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
                px[idx + 0] = 245;
                px[idx + 1] = 245;
                px[idx + 2] = 245;
                px[idx + 3] = 255;
            }
        }
    }
    return px;
}

LinuxCheckVerdict worst_verdict(LinuxCheckVerdict a, LinuxCheckVerdict b) {
    return static_cast<int>(a) >= static_cast<int>(b) ? a : b;
}

// Minimal dynamic X11 / XRandR / XShape ABI surface loaded via dlopen("libX11.so.6")
// so open-framegen runs cleanly on both X11/XWayland desktops and headless/pure-Wayland systems.
using XDisplay = void;
using XWindow = unsigned long;
using XAtom = unsigned long;
using XVisual = void;
using XGC = void*;
using XErrorHandlerFn = int (*)(XDisplay*, void*);

struct XErrorEventRaw {
    int type;
    XDisplay* display;
    unsigned long resourceid;
    unsigned long serial;
    unsigned char error_code;
    unsigned char request_code;
    unsigned char minor_code;
};

struct XWindowAttributesRaw {
    int x, y;
    int width, height;
    int border_width;
    int depth;
    XVisual* visual;
    XWindow root;
    int c_class;
    int bit_gravity;
    int win_gravity;
    int backing_store;
    unsigned long backing_planes;
    unsigned long backing_pixel;
    int save_under;
    unsigned long colormap;
    int map_installed;
    int map_state;
    long all_event_masks;
    long your_event_mask;
    long do_not_propagate_mask;
    int override_redirect;
    void* screen;
};

struct XSetWindowAttributesRaw {
    unsigned long background_pixmap;
    unsigned long background_pixel;
    unsigned long border_pixmap;
    unsigned long border_pixel;
    int bit_gravity;
    int win_gravity;
    int backing_store;
    unsigned long backing_planes;
    unsigned long backing_pixel;
    int save_under;
    long event_mask;
    long do_not_propagate_mask;
    int override_redirect;
    unsigned long colormap;
    unsigned long cursor;
};

struct XImageRaw {
    int width, height;
    int xoffset;
    int format;
    char* data;
    int byte_order;
    int bitmap_unit;
    int bitmap_bit_order;
    int bitmap_pad;
    int depth;
    int bytes_per_line;
    int bits_per_pixel;
    unsigned long red_mask;
    unsigned long green_mask;
    unsigned long blue_mask;
    void* obdata;
};

struct XRectangleRaw {
    short x, y;
    unsigned short width, height;
};

struct X11Api {
    void* lib_x11 = nullptr;
    void* lib_xext = nullptr;
    void* lib_xrandr = nullptr;
    void* lib_xcomp = nullptr;

    XDisplay* (*XOpenDisplay)(const char*) = nullptr;
    int (*XCloseDisplay)(XDisplay*) = nullptr;
    int (*XDefaultScreen)(XDisplay*) = nullptr;
    XWindow (*XRootWindow)(XDisplay*, int) = nullptr;
    int (*XDisplayWidth)(XDisplay*, int) = nullptr;
    int (*XDisplayHeight)(XDisplay*, int) = nullptr;
    XAtom (*XInternAtom)(XDisplay*, const char*, int) = nullptr;
    int (*XGetWindowProperty)(XDisplay*, XWindow, XAtom, long, long, int, XAtom, XAtom*, int*, unsigned long*, unsigned long*, unsigned char**) = nullptr;
    int (*XFree)(void*) = nullptr;
    int (*XQueryTree)(XDisplay*, XWindow, XWindow*, XWindow*, XWindow**, unsigned int*) = nullptr;
    int (*XFetchName)(XDisplay*, XWindow, char**) = nullptr;
    int (*XGetWindowAttributes)(XDisplay*, XWindow, XWindowAttributesRaw*) = nullptr;
    int (*XTranslateCoordinates)(XDisplay*, XWindow, XWindow, int, int, int*, int*, XWindow*) = nullptr;
    XImageRaw* (*XGetImage)(XDisplay*, XWindow, int, int, unsigned int, unsigned int, unsigned long, int) = nullptr;
    XWindow (*XCreateWindow)(XDisplay*, XWindow, int, int, unsigned int, unsigned int, unsigned int, int, unsigned int, XVisual*, unsigned long, XSetWindowAttributesRaw*) = nullptr;
    int (*XDestroyWindow)(XDisplay*, XWindow) = nullptr;
    int (*XMoveResizeWindow)(XDisplay*, XWindow, int, int, unsigned int, unsigned int) = nullptr;
    int (*XMapRaised)(XDisplay*, XWindow) = nullptr;
    int (*XUnmapWindow)(XDisplay*, XWindow) = nullptr;
    int (*XFreePixmap)(XDisplay*, XWindow) = nullptr;
    XGC (*XCreateGC)(XDisplay*, XWindow, unsigned long, void*) = nullptr;
    int (*XFreeGC)(XDisplay*, XGC) = nullptr;
    XImageRaw* (*XCreateImage)(XDisplay*, XVisual*, unsigned int, int, int, char*, unsigned int, unsigned int, int, int) = nullptr;
    int (*XPutImage)(XDisplay*, XWindow, XGC, XImageRaw*, int, int, int, int, unsigned int, unsigned int) = nullptr;
    int (*XFlush)(XDisplay*) = nullptr;
    int (*XSync)(XDisplay*, int) = nullptr;
    XVisual* (*XDefaultVisual)(XDisplay*, int) = nullptr;
    int (*XDefaultDepth)(XDisplay*, int) = nullptr;
    XErrorHandlerFn (*XSetErrorHandler)(XErrorHandlerFn) = nullptr;

    void (*XShapeCombineRectangles)(XDisplay*, XWindow, int, int, int, XRectangleRaw*, int, int, int) = nullptr;

    void* (*XRRGetScreenInfo)(XDisplay*, XWindow) = nullptr;
    short (*XRRConfigCurrentRate)(void*) = nullptr;
    void (*XRRFreeScreenConfigInfo)(void*) = nullptr;

    void (*XCompositeRedirectWindow)(XDisplay*, XWindow, int) = nullptr;
    void (*XCompositeUnredirectWindow)(XDisplay*, XWindow, int) = nullptr;
    XWindow (*XCompositeNameWindowPixmap)(XDisplay*, XWindow) = nullptr;

    bool load() {
        lib_x11 = dlopen("libX11.so.6", RTLD_LAZY);
        if (!lib_x11) return false;

        auto sym = [](void* h, const char* name, auto& fn) {
            fn = reinterpret_cast<std::decay_t<decltype(fn)>>(dlsym(h, name));
            return fn != nullptr;
        };

        bool ok =
            sym(lib_x11, "XOpenDisplay", XOpenDisplay) &&
            sym(lib_x11, "XCloseDisplay", XCloseDisplay) &&
            sym(lib_x11, "XDefaultScreen", XDefaultScreen) &&
            sym(lib_x11, "XRootWindow", XRootWindow) &&
            sym(lib_x11, "XDisplayWidth", XDisplayWidth) &&
            sym(lib_x11, "XDisplayHeight", XDisplayHeight) &&
            sym(lib_x11, "XInternAtom", XInternAtom) &&
            sym(lib_x11, "XGetWindowProperty", XGetWindowProperty) &&
            sym(lib_x11, "XFree", XFree) &&
            sym(lib_x11, "XQueryTree", XQueryTree) &&
            sym(lib_x11, "XFetchName", XFetchName) &&
            sym(lib_x11, "XGetWindowAttributes", XGetWindowAttributes) &&
            sym(lib_x11, "XTranslateCoordinates", XTranslateCoordinates) &&
            sym(lib_x11, "XGetImage", XGetImage) &&
            sym(lib_x11, "XCreateWindow", XCreateWindow) &&
            sym(lib_x11, "XDestroyWindow", XDestroyWindow) &&
            sym(lib_x11, "XMoveResizeWindow", XMoveResizeWindow) &&
            sym(lib_x11, "XMapRaised", XMapRaised) &&
            sym(lib_x11, "XUnmapWindow", XUnmapWindow) &&
            sym(lib_x11, "XFreePixmap", XFreePixmap) &&
            sym(lib_x11, "XCreateGC", XCreateGC) &&
            sym(lib_x11, "XFreeGC", XFreeGC) &&
            sym(lib_x11, "XCreateImage", XCreateImage) &&
            sym(lib_x11, "XPutImage", XPutImage) &&
            sym(lib_x11, "XFlush", XFlush) &&
            sym(lib_x11, "XSync", XSync) &&
            sym(lib_x11, "XDefaultVisual", XDefaultVisual) &&
            sym(lib_x11, "XDefaultDepth", XDefaultDepth) &&
            sym(lib_x11, "XSetErrorHandler", XSetErrorHandler);

        lib_xext = dlopen("libXext.so.6", RTLD_LAZY);
        if (lib_xext) {
            sym(lib_xext, "XShapeCombineRectangles", XShapeCombineRectangles);
        }
        lib_xrandr = dlopen("libXrandr.so.2", RTLD_LAZY);
        if (lib_xrandr) {
            sym(lib_xrandr, "XRRGetScreenInfo", XRRGetScreenInfo);
            sym(lib_xrandr, "XRRConfigCurrentRate", XRRConfigCurrentRate);
            sym(lib_xrandr, "XRRFreeScreenConfigInfo", XRRFreeScreenConfigInfo);
        }
        lib_xcomp = dlopen("libXcomposite.so.1", RTLD_LAZY);
        if (lib_xcomp) {
            sym(lib_xcomp, "XCompositeRedirectWindow", XCompositeRedirectWindow);
            sym(lib_xcomp, "XCompositeUnredirectWindow", XCompositeUnredirectWindow);
            sym(lib_xcomp, "XCompositeNameWindowPixmap", XCompositeNameWindowPixmap);
        }
        return ok;
    }

    ~X11Api() {
        if (lib_xcomp) dlclose(lib_xcomp);
        if (lib_xrandr) dlclose(lib_xrandr);
        if (lib_xext) dlclose(lib_xext);
        if (lib_x11) dlclose(lib_x11);
    }
};

std::atomic<bool> g_x11_error_seen{false};
std::atomic<int> g_x11_last_error_code{0};
int ignore_x11_error(XDisplay*, void* ev) {
    g_x11_error_seen.store(true);
    if (ev) {
        g_x11_last_error_code.store(static_cast<int>(static_cast<const XErrorEventRaw*>(ev)->error_code));
    }
    return 0;
}

std::mutex g_x11_err_mu;
int g_x11_err_depth = 0;
XErrorHandlerFn g_x11_prev_error_handler = nullptr;

struct ScopedX11ErrorHandler {
    X11Api& x11;
    bool active = false;
    explicit ScopedX11ErrorHandler(X11Api& api) : x11(api) {
        if (x11.XSetErrorHandler) {
            std::lock_guard<std::mutex> lk(g_x11_err_mu);
            if (g_x11_err_depth == 0) {
                g_x11_prev_error_handler = x11.XSetErrorHandler(ignore_x11_error);
            }
            ++g_x11_err_depth;
            active = true;
        }
    }
    ~ScopedX11ErrorHandler() {
        if (active && x11.XSetErrorHandler) {
            std::lock_guard<std::mutex> lk(g_x11_err_mu);
            --g_x11_err_depth;
            if (g_x11_err_depth == 0) {
                x11.XSetErrorHandler(g_x11_prev_error_handler);
                g_x11_prev_error_handler = nullptr;
            }
        }
    }
};

struct ScopedX11Display {
    X11Api& x11;
    XDisplay* dpy = nullptr;
    ScopedX11Display(X11Api& api, XDisplay* d) : x11(api), dpy(d) {}
    ~ScopedX11Display() {
        if (dpy && x11.XCloseDisplay) {
            if (x11.XSync) x11.XSync(dpy, 0);
            x11.XCloseDisplay(dpy);
            dpy = nullptr;
        }
    }
};

std::string get_x11_window_title(X11Api& x11, XDisplay* dpy, XWindow w) {
    XAtom utf8 = x11.XInternAtom(dpy, "UTF8_STRING", 0);
    XAtom net_wm_name = x11.XInternAtom(dpy, "_NET_WM_NAME", 0);
    XAtom actual_type = 0;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char* prop = nullptr;
    if (net_wm_name && utf8 &&
        x11.XGetWindowProperty(dpy, w, net_wm_name, 0, 256, 0, utf8, &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == 0 &&
        prop) {
        std::string title(reinterpret_cast<char*>(prop), nitems);
        x11.XFree(prop);
        if (!title.empty()) return title;
    }
    char* wm_name = nullptr;
    if (x11.XFetchName(dpy, w, &wm_name) != 0 && wm_name) {
        std::string title(wm_name);
        x11.XFree(wm_name);
        return title;
    }
    return {};
}

int32_t get_x11_window_pid(X11Api& x11, XDisplay* dpy, XWindow w) {
    XAtom pid_atom = x11.XInternAtom(dpy, "_NET_WM_PID", 0);
    XAtom cardinal = x11.XInternAtom(dpy, "CARDINAL", 0);
    XAtom actual_type = 0;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char* prop = nullptr;
    if (pid_atom && cardinal &&
        x11.XGetWindowProperty(dpy, w, pid_atom, 0, 1, 0, cardinal, &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == 0 &&
        prop && nitems >= 1) {
        // X11 format-32 properties are returned as native unsigned long values even on 64-bit hosts.
        const unsigned long pid = *reinterpret_cast<const unsigned long*>(prop);
        x11.XFree(prop);
        return static_cast<int32_t>(pid);
    }
    if (prop) x11.XFree(prop);
    return 0;
}

void collect_x11_tree_windows(X11Api& x11, XDisplay* dpy, XWindow node, int depth,
                              std::vector<XWindow>& out) {
    if (depth > 4) return;
    XWindow r_ret = 0, p_ret = 0;
    XWindow* children = nullptr;
    unsigned int nchild = 0;
    if (x11.XQueryTree(dpy, node, &r_ret, &p_ret, &children, &nchild) && children) {
        for (unsigned int i = 0; i < nchild; ++i) {
            out.push_back(children[i]);
            collect_x11_tree_windows(x11, dpy, children[i], depth + 1, out);
        }
        x11.XFree(children);
    }
}

} // namespace

const char* linux_verdict_label(LinuxCheckVerdict v) {
    switch (v) {
    case LinuxCheckVerdict::Pass: return "PASS";
    case LinuxCheckVerdict::Warn: return "WARN";
    default: return "FAIL";
    }
}

double query_linux_display_hz(uint32_t* out_w, uint32_t* out_h) {
    double hz = 60.0;
    if (out_w) *out_w = 1920;
    if (out_h) *out_h = 1080;

    X11Api x11;
    if (!x11.load()) return hz;
    XDisplay* dpy = x11.XOpenDisplay(nullptr);
    if (!dpy) return hz;

    const int scr = x11.XDefaultScreen(dpy);
    const int dw = x11.XDisplayWidth(dpy, scr);
    const int dh = x11.XDisplayHeight(dpy, scr);
    if (out_w && dw > 0) *out_w = static_cast<uint32_t>(dw);
    if (out_h && dh > 0) *out_h = static_cast<uint32_t>(dh);

    if (x11.XRRGetScreenInfo && x11.XRRConfigCurrentRate && x11.XRRFreeScreenConfigInfo) {
        void* cfg = x11.XRRGetScreenInfo(dpy, x11.XRootWindow(dpy, scr));
        if (cfg) {
            short rate = x11.XRRConfigCurrentRate(cfg);
            if (rate > 1) hz = static_cast<double>(rate);
            x11.XRRFreeScreenConfigInfo(cfg);
        }
    }
    x11.XCloseDisplay(dpy);
    return hz;
}

std::vector<LinuxWindowEntry> enumerate_linux_windows() {
    std::vector<LinuxWindowEntry> out;
    X11Api x11;
    if (!x11.load()) return out;
    XDisplay* dpy = x11.XOpenDisplay(nullptr);
    if (!dpy) return out;
    ScopedX11ErrorHandler err_guard(x11);
    ScopedX11Display dpy_guard(x11, dpy);

    const int scr = x11.XDefaultScreen(dpy);
    const XWindow root = x11.XRootWindow(dpy, scr);
    const int disp_w = x11.XDisplayWidth(dpy, scr);
    const int disp_h = x11.XDisplayHeight(dpy, scr);
    const pid_t self_pid = getpid();

    std::vector<XWindow> candidates;
    XAtom client_list = x11.XInternAtom(dpy, "_NET_CLIENT_LIST", 0);
    XAtom window_type = x11.XInternAtom(dpy, "WINDOW", 0);
    XAtom actual_type = 0;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char* prop = nullptr;
    if (client_list && window_type &&
        x11.XGetWindowProperty(dpy, root, client_list, 0, 1024, 0, window_type,
                               &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == 0 &&
        prop && nitems > 0) {
        const auto* wins = reinterpret_cast<const XWindow*>(prop);
        candidates.assign(wins, wins + nitems);
    }
    if (prop) x11.XFree(prop);

    // Also walk reparented/unlisted descendants (e.g. XWayland/minimal X11 clients without EWMH WM frames).
    collect_x11_tree_windows(x11, dpy, root, 0, candidates);

    std::vector<XWindow> seen;
    seen.reserve(candidates.size());
    for (XWindow w : candidates) {
        if (w == 0 || std::find(seen.begin(), seen.end(), w) != seen.end()) continue;
        seen.push_back(w);
        XWindowAttributesRaw attr{};
        if (!x11.XGetWindowAttributes(dpy, w, &attr)) continue;
        if (attr.map_state != 2 /* IsViewable */ || attr.width < 32 || attr.height < 32) continue;

        const std::string title = get_x11_window_title(x11, dpy, w);
        if (title.empty()) continue;

        const int32_t pid = get_x11_window_pid(x11, dpy, w);
        if (pid == self_pid) continue;
        const std::string exe = read_proc_comm(pid);
        if (is_excluded_linux_exe(exe)) continue;

        int rx = attr.x, ry = attr.y;
        XWindow child_ret = 0;
        x11.XTranslateCoordinates(dpy, w, root, 0, 0, &rx, &ry, &child_ret);

        LinuxWindowEntry e{};
        e.window_id = static_cast<uint64_t>(w);
        e.pid = pid;
        e.exe_name = exe;
        e.title = title;
        e.x = rx;
        e.y = ry;
        e.width = static_cast<uint32_t>(attr.width);
        e.height = static_cast<uint32_t>(attr.height);
        e.is_borderless_fullscreen =
            (disp_w >= 640 && disp_h >= 360 &&
             attr.width >= (disp_w * 98) / 100 &&
             attr.height >= (disp_h * 98) / 100);
        out.push_back(std::move(e));
    }

    return out;
}

bool find_linux_window_by_query(const std::string& query, LinuxWindowEntry& out_entry) {
    if (query.empty()) return false;
    const std::string needle = to_lower_str(query);
    const auto windows = enumerate_linux_windows();
    for (const auto& w : windows) {
        if (!w.exe_name.empty() && to_lower_str(w.exe_name) == needle) {
            out_entry = w;
            return true;
        }
    }
    for (const auto& w : windows) {
        if (to_lower_str(w.title).find(needle) != std::string::npos) {
            out_entry = w;
            return true;
        }
    }
    return false;
}

bool find_linux_window_by_id(uint64_t window_id, LinuxWindowEntry& out_entry) {
    if (window_id == 0) return false;
    for (const auto& w : enumerate_linux_windows()) {
        if (w.window_id == window_id) {
            out_entry = w;
            return true;
        }
    }
    return false;
}

LinuxSystemCheckReport run_linux_system_check(const LinuxSystemCheckOptions& opts) {
    LinuxSystemCheckReport r{};

    r.cpu_name = query_cpu_brand_linux();
    r.logical_cores = query_logical_cores_linux();

    QpcClock clock;
    double max_err_ms = 0.0;
    for (int i = 0; i < 5; ++i) {
        const uint64_t t0 = clock.now_us();
        const uint64_t target = t0 + 2000ULL;
        clock.sleep_until_us(target);
        const uint64_t t1 = clock.now_us();
        const double err_ms = (t1 >= target) ? static_cast<double>(t1 - target) / 1000.0 : 0.0;
        max_err_ms = std::max(max_err_ms, err_ms);
    }
    r.timer_jitter_ms = max_err_ms;
    if (r.timer_jitter_ms > 2.5) {
        r.cpu_verdict = LinuxCheckVerdict::Warn;
        r.cpu_note = "Timer jitter above 2.5 ms; background load may affect pacing";
    } else if (r.logical_cores < 4) {
        r.cpu_verdict = LinuxCheckVerdict::Warn;
        r.cpu_note = "Fewer than 4 logical cores detected";
    } else {
        r.cpu_verdict = LinuxCheckVerdict::Pass;
        r.cpu_note = "clock_nanosleep(CLOCK_MONOTONIC) pacing nominal";
    }

    const char* xdg_sess = std::getenv("XDG_SESSION_TYPE");
    const char* wayland_disp = std::getenv("WAYLAND_DISPLAY");
    const char* x11_disp = std::getenv("DISPLAY");
    r.session_type = xdg_sess ? std::string(xdg_sess) : (wayland_disp ? "wayland" : (x11_disp ? "x11" : "headless"));
    r.display_hz = query_linux_display_hz(&r.display_width, &r.display_height);
    r.display_name = x11_disp ? ("X11 Display (" + std::string(x11_disp) + ")") : "Headless / Wayland";
    if (!x11_disp && !wayland_disp) {
        r.display_verdict = LinuxCheckVerdict::Warn;
        r.display_note = "No DISPLAY or WAYLAND_DISPLAY set (headless compute mode)";
    } else if (r.display_hz >= 90.0) {
        r.display_verdict = LinuxCheckVerdict::Pass;
        r.display_note = "High-refresh display detected";
    } else {
        r.display_verdict = LinuxCheckVerdict::Warn;
        r.display_note = "Sub-90 Hz refresh; 30->60 FPS mode supported";
    }

    try {
        VulkanContext ctx(opts.app_cfg.force_warp, opts.app_cfg.adapter_index, opts.app_cfg.adapter_filter);
        const auto& info = ctx.adapter_info();
        r.gpu_name = info.name;
        r.gpu_vendor = info.vendor;
        r.gpu_vram_mb = info.dedicated_vram_mb;
        r.gpu_is_uma = info.is_uma;
        r.gpu_is_software = info.is_software;

        if (r.gpu_is_software) {
            r.gpu_verdict = LinuxCheckVerdict::Warn;
            r.gpu_note = "Software Vulkan driver (Lavapipe) active";
        } else {
            r.gpu_verdict = LinuxCheckVerdict::Pass;
            r.gpu_note = "Vulkan compute device ready";
        }

        const uint32_t probe_w = r.gpu_is_software ? 640u : 1280u;
        const uint32_t probe_h = r.gpu_is_software ? 360u : 720u;
        r.probe_width = probe_w;
        r.probe_height = probe_h;

        VulkanFrameInterpolator interp(ctx, opts.app_cfg.shader, {}, opts.app_cfg.backend, opts.app_cfg.quality);
        interp.initialize(probe_w, probe_h);
        r.active_backend = "Vulkan";
        r.active_quality = quality_str(interp.active_quality());

        if (opts.run_pipeline_probe) {
            interp.set_profiling_enabled(true);
            auto in_tex = interp.create_input_texture(probe_w, probe_h);
            auto out_tex = interp.create_output_texture(probe_w, probe_h);

            std::vector<double> an_ms, wp_ms, cyc_ms;
            for (int f = 0; f < 6; ++f) {
                auto pixels = make_probe_frame(probe_w, probe_h, f);
                interp.upload_rgba8(in_tex, pixels, probe_w, probe_h);
                interp.push_frame(in_tex);
                interp.render_phase(0.5f, out_tex);
                if (f >= 2) {
                    const auto& tm = interp.last_timings();
                    an_ms.push_back(tm.analysis_total_ms());
                    wp_ms.push_back(tm.pass4_warp_ms);
                    cyc_ms.push_back(tm.analysis_total_ms() + tm.pass4_warp_ms);
                }
            }

            r.pipeline_tested = true;
            r.analysis_ms = median_vec(an_ms);
            r.warp_ms = median_vec(wp_ms);
            r.cycle_ms = median_vec(cyc_ms);
            TargetRateConfig rate_cfg = opts.app_cfg.rate;
            if (rate_cfg.display_max_hz <= 0.0 && r.display_hz > 0.0) {
                rate_cfg.display_max_hz = r.display_hz;
            }
            double target_hz = FramePacer::effective_target_fps(rate_cfg, 60.0);
            if (target_hz <= 0.0) target_hz = r.display_hz;
            r.frame_budget_ms = 1000.0 / std::max(target_hz, 30.0);

            const auto out_pixels = interp.download_rgba8(out_tex, probe_w, probe_h);
            bool any_nonzero = false;
            for (size_t i = 0; i < out_pixels.size(); i += 128) {
                if (out_pixels[i] != 0) {
                    any_nonzero = true;
                    break;
                }
            }
            if (!any_nonzero) {
                r.pipeline_verdict = LinuxCheckVerdict::Fail;
                r.pipeline_note = "Interpolator produced blank output";
            } else if (r.gpu_is_software) {
                r.pipeline_verdict = LinuxCheckVerdict::Pass;
                r.pipeline_note = "Lavapipe functional probe passed (software timing not real-time)";
            } else if (r.cycle_ms > r.frame_budget_ms) {
                r.pipeline_verdict = LinuxCheckVerdict::Warn;
                r.pipeline_note = "GPU time exceeds target frame budget; try Balanced or Performance";
            } else {
                r.pipeline_verdict = LinuxCheckVerdict::Pass;
                r.pipeline_note = "Vulkan compute pipeline within frame budget";
            }
        }
    } catch (const std::exception& ex) {
        r.gpu_verdict = LinuxCheckVerdict::Fail;
        r.gpu_note = ex.what();
        r.pipeline_verdict = LinuxCheckVerdict::Fail;
        r.pipeline_note = "Vulkan initialization failed";
    }

    r.overall = worst_verdict(
        worst_verdict(r.cpu_verdict, r.display_verdict),
        worst_verdict(r.gpu_verdict, r.pipeline_verdict));
    return r;
}

LinuxLiveSessionStats run_linux_live_session(
    const LinuxLiveSessionOptions& opts,
    LinuxLiveSessionController* controller) {
    X11Api x11;
    if (!x11.load()) {
        throw std::runtime_error("libX11.so.6 is required for Linux X11/XWayland live capture.");
    }
    XDisplay* dpy = x11.XOpenDisplay(nullptr);
    if (!dpy) {
        throw std::runtime_error("Unable to open X11 display (check DISPLAY environment variable).");
    }
    ScopedX11ErrorHandler err_guard(x11);
    ScopedX11Display dpy_guard(x11, dpy);

    LinuxWindowEntry target{};
    if (!find_linux_window_by_id(opts.target_window_id, target)) {
        throw std::runtime_error("Target X11 window ID not found or no longer viewable.");
    }

    AppConfig cfg = opts.app_cfg;
    if (cfg.rate.display_max_hz <= 0.0) {
        cfg.rate.display_max_hz = query_linux_display_hz();
    }

    VulkanContext ctx(cfg.force_warp, cfg.adapter_index, cfg.adapter_filter);
    VulkanFrameInterpolator interp(ctx, cfg.shader, {}, cfg.backend, cfg.quality);
    interp.initialize(target.width, target.height);
    interp.set_profiling_enabled(opts.profile_gpu);

    auto in_tex = interp.create_input_texture(target.width, target.height);
    auto out_tex = interp.create_output_texture(target.width, target.height);

    const int scr = x11.XDefaultScreen(dpy);
    const XWindow root = x11.XRootWindow(dpy, scr);
    const int depth = x11.XDefaultDepth(dpy, scr);
    XVisual* vis = x11.XDefaultVisual(dpy, scr);

    XSetWindowAttributesRaw swa{};
    swa.override_redirect = 1;
    // Create click-through overlay window positioned directly over target window
    constexpr unsigned long kCWOverrideRedirect = (1UL << 9);
    XWindow overlay = x11.XCreateWindow(
        dpy, root,
        target.x, target.y, target.width, target.height,
        0, depth, 1 /* InputOutput */, vis, kCWOverrideRedirect, &swa);
    if (overlay && x11.XShapeCombineRectangles) {
        // Empty ShapeInput (kind=2) makes the overlay 100% click-through
        x11.XShapeCombineRectangles(dpy, overlay, 2 /* ShapeInput */, 0, 0, nullptr, 0, 0 /* ShapeSet */, 0);
    }
    if (overlay) {
        x11.XMapRaised(dpy, overlay);
        x11.XFlush(dpy);
    }
    XGC gc = overlay ? x11.XCreateGC(dpy, overlay, 0, nullptr) : nullptr;
    bool overlay_mapped = (overlay != 0);

    // Prefer offscreen XComposite backing pixmap when available so the overlay above target
    // never creates a capture feedback loop.
    bool composite_redirected = false;
    bool composite_active = false;
    XWindow composite_pixmap = 0;
    const XWindow target_xid = static_cast<XWindow>(opts.target_window_id);
    if (x11.XCompositeNameWindowPixmap) {
        bool try_name_pixmap = true;
        if (x11.XCompositeRedirectWindow) {
            g_x11_error_seen.store(false);
            g_x11_last_error_code.store(0);
            x11.XCompositeRedirectWindow(dpy, target_xid, 0 /* CompositeRedirectAutomatic */);
            x11.XSync(dpy, 0);
            if (!g_x11_error_seen.load()) {
                composite_redirected = true;
            } else if (g_x11_last_error_code.load() != 10 /* BadAccess */) {
                try_name_pixmap = false;
            }
        }
        if (try_name_pixmap) {
            g_x11_error_seen.store(false);
            g_x11_last_error_code.store(0);
            composite_pixmap = x11.XCompositeNameWindowPixmap(dpy, target_xid);
            x11.XSync(dpy, 0);
            if (g_x11_error_seen.load()) {
                composite_pixmap = 0;
            } else if (composite_pixmap != 0) {
                composite_active = true;
            }
        }
    }

    const XAtom active_win_atom = x11.XInternAtom(dpy, "_NET_ACTIVE_WINDOW", 0);
    const XAtom window_type_atom = x11.XInternAtom(dpy, "WINDOW", 0);
    auto query_active_x11_window = [&]() -> XWindow {
        if (!active_win_atom || !window_type_atom) return 0;
        XAtom actual_type = 0;
        int actual_fmt = 0;
        unsigned long nitems = 0, bytes_after = 0;
        unsigned char* prop = nullptr;
        if (x11.XGetWindowProperty(dpy, root, active_win_atom, 0, 1, 0, window_type_atom,
                                   &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == 0 &&
            prop && nitems >= 1) {
            const XWindow aw = *reinterpret_cast<const XWindow*>(prop);
            x11.XFree(prop);
            return aw;
        }
        if (prop) x11.XFree(prop);
        return 0;
    };

    WakeSignal sig_wake;
    g_linux_sig_stop.store(false);
    g_linux_sig_wake = &sig_wake;
    auto prev_sigint = std::signal(SIGINT, linux_signal_handler);
    auto prev_sigterm = std::signal(SIGTERM, linux_signal_handler);

    const void* ctrl_wake = controller ? controller->stop_signal.native_handle() : nullptr;
    const void* wakes[2] = {sig_wake.native_handle(), ctrl_wake};
    const uint32_t wake_n = ctrl_wake ? 2u : 1u;

    QpcClock clock;
    FramePacer pacer(cfg.rate);
    std::vector<double> present_dts_ms, analysis_ms, warp_ms;
    std::vector<uint8_t> rgba_buf(static_cast<size_t>(target.width) * target.height * 4u);
    std::vector<uint8_t> ximg_buf(static_cast<size_t>(target.width) * target.height * 4u);

    LinuxLiveSessionStats stats{};
    stats.active_backend = "Vulkan";
    stats.active_quality = quality_str(interp.active_quality());
    stats.active_capture = composite_pixmap ? "X11 (XComposite)" : "X11";

    const uint64_t start_us = clock.now_us();
    int32_t cur_x = target.x;
    int32_t cur_y = target.y;
    bool paused_by_fg = false;
    bool has_prev_present = false;
    uint64_t prev_present_us = 0;
    double last_present_dt_ms = 0.0;
    std::string exit_reason = "completed";

    while (!(controller && controller->stop_requested.load()) && !g_linux_sig_stop.load()) {
        const uint64_t now_us = clock.now_us();
        if (opts.max_seconds > 0.0 &&
            static_cast<double>(now_us - start_us) >= opts.max_seconds * 1000000.0) {
            exit_reason = "max_seconds_elapsed";
            break;
        }

        XWindowAttributesRaw cur_attr{};
        if (!x11.XGetWindowAttributes(dpy, target_xid, &cur_attr) ||
            cur_attr.map_state != 2) {
            exit_reason = "target_window_closed";
            break;
        }

        const uint32_t cap_w = static_cast<uint32_t>(std::max(16, cur_attr.width));
        const uint32_t cap_h = static_cast<uint32_t>(std::max(16, cur_attr.height));
        int rx = cur_x, ry = cur_y;
        XWindow child_ret = 0;
        if (x11.XTranslateCoordinates(dpy, target_xid, root, 0, 0, &rx, &ry, &child_ret)) {
            if (overlay && (rx != cur_x || ry != cur_y || cap_w != interp.width() || cap_h != interp.height())) {
                cur_x = rx;
                cur_y = ry;
                x11.XMoveResizeWindow(dpy, overlay, rx, ry, cap_w, cap_h);
                x11.XFlush(dpy);
            }
        }

        if (!opts.no_foreground_gate && overlay) {
            const XWindow active_w = query_active_x11_window();
            const bool focused = (active_w == 0 || active_w == target_xid || active_w == overlay);
            if (!focused && overlay_mapped) {
                x11.XUnmapWindow(dpy, overlay);
                x11.XFlush(dpy);
                overlay_mapped = false;
                paused_by_fg = true;
                if (controller) controller->overlay_paused.store(true);
            } else if (focused && !overlay_mapped) {
                x11.XMapRaised(dpy, overlay);
                x11.XFlush(dpy);
                overlay_mapped = true;
                paused_by_fg = false;
                if (controller) controller->overlay_paused.store(false);
            }
        }

        if (paused_by_fg) {
            pacer.reset();
            interp.reset_temporal_state();
            has_prev_present = false;
            clock.sleep_until_us_interruptible(now_us + 25000ULL, wakes, wake_n);
            continue;
        }

        if (cap_w != interp.width() || cap_h != interp.height()) {
            interp.initialize(cap_w, cap_h);
            in_tex = interp.create_input_texture(cap_w, cap_h);
            out_tex = interp.create_output_texture(cap_w, cap_h);
            rgba_buf.resize(static_cast<size_t>(cap_w) * cap_h * 4u);
            ximg_buf.resize(static_cast<size_t>(cap_w) * cap_h * 4u);
            pacer.reset();
            has_prev_present = false;
            if ((composite_redirected || composite_active) && x11.XCompositeNameWindowPixmap) {
                if (composite_pixmap) x11.XFreePixmap(dpy, composite_pixmap);
                g_x11_error_seen.store(false);
                g_x11_last_error_code.store(0);
                composite_pixmap = x11.XCompositeNameWindowPixmap(dpy, target_xid);
                x11.XSync(dpy, 0);
                if (g_x11_error_seen.load()) composite_pixmap = 0;
            }
        }

        g_x11_error_seen.store(false);
        const XWindow cap_drawable = composite_pixmap ? composite_pixmap : target_xid;
        XImageRaw* ximg = x11.XGetImage(dpy, cap_drawable, 0, 0, cap_w, cap_h, ~0UL, 2 /* ZPixmap */);
        if ((!ximg || g_x11_error_seen.load()) && composite_pixmap) {
            if (ximg) { x11.XFree(ximg->data); x11.XFree(ximg); ximg = nullptr; }
            x11.XFreePixmap(dpy, composite_pixmap);
            composite_pixmap = 0;
            if ((composite_redirected || composite_active) && x11.XCompositeNameWindowPixmap) {
                g_x11_error_seen.store(false);
                g_x11_last_error_code.store(0);
                composite_pixmap = x11.XCompositeNameWindowPixmap(dpy, target_xid);
                x11.XSync(dpy, 0);
                if (g_x11_error_seen.load()) {
                    composite_pixmap = 0;
                } else if (composite_pixmap) {
                    g_x11_error_seen.store(false);
                    ximg = x11.XGetImage(dpy, composite_pixmap, 0, 0, cap_w, cap_h, ~0UL, 2 /* ZPixmap */);
                    if (!ximg || g_x11_error_seen.load()) {
                        if (ximg) { x11.XFree(ximg->data); x11.XFree(ximg); ximg = nullptr; }
                        x11.XFreePixmap(dpy, composite_pixmap);
                        composite_pixmap = 0;
                    }
                }
            }
            if (!ximg) {
                g_x11_error_seen.store(false);
                ximg = x11.XGetImage(dpy, target_xid, 0, 0, cap_w, cap_h, ~0UL, 2 /* ZPixmap */);
            }
        }
        if (!ximg || g_x11_error_seen.load()) {
            if (ximg) { x11.XFree(ximg->data); x11.XFree(ximg); }
            clock.sleep_until_us_interruptible(now_us + 8000ULL, wakes, wake_n);
            continue;
        }

        // Convert BGRA ZPixmap -> RGBA8 for compute pipeline
        const auto* src_bytes = reinterpret_cast<const uint8_t*>(ximg->data);
        const int bpp = std::max(1, ximg->bits_per_pixel / 8);
        for (uint32_t y = 0; y < cap_h; ++y) {
            const uint8_t* row = src_bytes + static_cast<size_t>(y) * static_cast<size_t>(ximg->bytes_per_line);
            for (uint32_t x = 0; x < cap_w; ++x) {
                const size_t dst_i = (static_cast<size_t>(y) * cap_w + x) * 4u;
                const uint8_t* px = row + static_cast<size_t>(x) * static_cast<size_t>(bpp);
                rgba_buf[dst_i + 0] = (bpp >= 3) ? px[2] : px[0];
                rgba_buf[dst_i + 1] = (bpp >= 3) ? px[1] : px[0];
                rgba_buf[dst_i + 2] = px[0];
                rgba_buf[dst_i + 3] = 255;
            }
        }
        x11.XFree(ximg->data);
        x11.XFree(ximg);

        interp.upload_rgba8(in_tex, rgba_buf, cap_w, cap_h);
        interp.push_frame(in_tex);
        ++stats.captured_frames;
        if (controller) controller->captured_frames.store(stats.captured_frames);
        if (opts.profile_gpu && interp.frame_count() >= 2) {
            analysis_ms.push_back(interp.last_timings().analysis_total_ms());
        }

        auto jobs = pacer.on_input_frame(clock.now_us());
        if (controller) {
            controller->estimated_input_fps.store(pacer.estimated_input_fps());
            controller->effective_target_hz.store(
                FramePacer::effective_target_fps(cfg.rate, pacer.estimated_input_fps()));
        }

        const double t_out_us = pacer.current_output_period_us();
        const uint64_t late_thresh_us = std::max<uint64_t>(2000ULL, static_cast<uint64_t>(0.75 * t_out_us));

        for (size_t idx = 0; idx < jobs.size(); ++idx) {
            if ((controller && controller->stop_requested.load()) || g_linux_sig_stop.load()) break;
            const auto& job = jobs[idx];
            const uint64_t pre_render_now = clock.now_us();
            if (!job.is_passthrough_only && pre_render_now > job.present_deadline_us + late_thresh_us &&
                (idx + 1 < jobs.size() || pre_render_now > job.present_deadline_us + 2ULL * late_thresh_us)) {
                ++stats.dropped_frames;
                if (controller) controller->dropped_frames.store(stats.dropped_frames);
                continue;
            }

            interp.render_phase(job.alpha, out_tex);
            if (opts.profile_gpu && !job.is_passthrough_only && interp.frame_count() >= 2) {
                warp_ms.push_back(interp.last_timings().pass4_warp_ms);
            }
            if (opts.show_fps_overlay) {
                const double in_hz = pacer.estimated_input_fps();
                const double out_hz = FramePacer::effective_target_fps(cfg.rate, in_hz);
                const double dt_ms = has_prev_present ? last_present_dt_ms : (1000.0 / std::max(out_hz, 1.0));
                char hud[64]{};
                std::snprintf(hud, sizeof(hud), "OFG %d->%d FPS | Vulkan | %.1fms",
                    static_cast<int>(std::llround(in_hz)),
                    static_cast<int>(std::llround(out_hz)),
                    dt_ms);
                interp.render_fps_overlay(out_tex, hud);
            }

            clock.sleep_until_us_interruptible(job.present_deadline_us, wakes, wake_n);
            if ((controller && controller->stop_requested.load()) || g_linux_sig_stop.load()) break;

            if (overlay && gc && overlay_mapped) {
                auto out_rgba = interp.download_rgba8(out_tex, cap_w, cap_h);
                for (size_t i = 0; i < out_rgba.size(); i += 4) {
                    ximg_buf[i + 0] = out_rgba[i + 2];
                    ximg_buf[i + 1] = out_rgba[i + 1];
                    ximg_buf[i + 2] = out_rgba[i + 0];
                    ximg_buf[i + 3] = 255;
                }
                XImageRaw* put_img = x11.XCreateImage(
                    dpy, vis, static_cast<unsigned int>(depth), 2 /* ZPixmap */, 0,
                    reinterpret_cast<char*>(ximg_buf.data()), cap_w, cap_h, 32, static_cast<int>(cap_w * 4u));
                if (put_img) {
                    x11.XPutImage(dpy, overlay, gc, put_img, 0, 0, 0, 0, cap_w, cap_h);
                    put_img->data = nullptr;
                    x11.XFree(put_img);
                    x11.XFlush(dpy);
                }
            }

            const uint64_t pnow = clock.now_us();
            if (has_prev_present && pnow >= prev_present_us) {
                double dt = static_cast<double>(pnow - prev_present_us) / 1000.0;
                last_present_dt_ms = dt;
                present_dts_ms.push_back(dt);
                if (controller) controller->recent_present_dt_ms.store(dt);
            }
            prev_present_us = pnow;
            has_prev_present = true;
            ++stats.presented_frames;
            if (!job.is_passthrough_only) ++stats.synthesized_frames;
            if (controller) {
                controller->presented_frames.store(stats.presented_frames);
                controller->synthesized_frames.store(stats.synthesized_frames);
            }
        }
    }

    std::signal(SIGINT, prev_sigint);
    std::signal(SIGTERM, prev_sigterm);
    g_linux_sig_wake = nullptr;
    if (g_linux_sig_stop.load()) exit_reason = "ctrl_c";
    else if (controller && controller->stop_requested.load()) exit_reason = "stopped_by_user";

    if (composite_pixmap) x11.XFreePixmap(dpy, composite_pixmap);
    if (composite_redirected && x11.XCompositeUnredirectWindow) {
        x11.XCompositeUnredirectWindow(dpy, target_xid, 0);
    }
    if (gc) x11.XFreeGC(dpy, gc);
    if (overlay) x11.XDestroyWindow(dpy, overlay);
    x11.XSync(dpy, 0);

    stats.effective_target_hz = FramePacer::effective_target_fps(cfg.rate, pacer.estimated_input_fps());
    stats.p50_present_dt_ms = percentile_vec(present_dts_ms, 0.50);
    stats.p95_present_dt_ms = percentile_vec(present_dts_ms, 0.95);
    stats.median_analysis_ms = median_vec(analysis_ms);
    stats.median_warp_ms = median_vec(warp_ms);
    stats.exit_reason = exit_reason;
    return stats;
}

} // namespace ofg
