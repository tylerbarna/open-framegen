#include "core/qpc_clock.h"

#include <dlfcn.h>
#include <unistd.h>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

using XDisplay = void;
using XWindow = unsigned long;
using XAtom = unsigned long;
using XGC = void*;

struct XImageRaw {
    int width, height, xoffset, format;
    char* data;
    int byte_order, bitmap_unit, bitmap_bit_order, bitmap_pad, depth;
    int bytes_per_line, bits_per_pixel;
    unsigned long red_mask, green_mask, blue_mask;
    void* obdata;
};

} // namespace

int main(int argc, char** argv) {
    double seconds = 3.5;
    double fps = 60.0;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--seconds" && i + 1 < argc) seconds = std::stod(argv[++i]);
        else if (arg == "--fps" && i + 1 < argc) fps = std::max(1.0, std::stod(argv[++i]));
    }

    void* lib = dlopen("libX11.so.6", RTLD_LAZY);
    if (!lib) {
        std::cerr << "libX11.so.6 unavailable\n";
        return 1;
    }
    auto pXOpenDisplay = reinterpret_cast<XDisplay* (*)(const char*)>(dlsym(lib, "XOpenDisplay"));
    auto pXCloseDisplay = reinterpret_cast<int (*)(XDisplay*)>(dlsym(lib, "XCloseDisplay"));
    auto pXDefaultScreen = reinterpret_cast<int (*)(XDisplay*)>(dlsym(lib, "XDefaultScreen"));
    auto pXRootWindow = reinterpret_cast<XWindow (*)(XDisplay*, int)>(dlsym(lib, "XRootWindow"));
    auto pXCreateSimpleWindow = reinterpret_cast<XWindow (*)(XDisplay*, XWindow, int, int, unsigned int, unsigned int, unsigned int, unsigned long, unsigned long)>(dlsym(lib, "XCreateSimpleWindow"));
    auto pXStoreName = reinterpret_cast<int (*)(XDisplay*, XWindow, const char*)>(dlsym(lib, "XStoreName"));
    auto pXMapWindow = reinterpret_cast<int (*)(XDisplay*, XWindow)>(dlsym(lib, "XMapWindow"));
    auto pXDestroyWindow = reinterpret_cast<int (*)(XDisplay*, XWindow)>(dlsym(lib, "XDestroyWindow"));
    auto pXCreateGC = reinterpret_cast<XGC (*)(XDisplay*, XWindow, unsigned long, void*)>(dlsym(lib, "XCreateGC"));
    auto pXFreeGC = reinterpret_cast<int (*)(XDisplay*, XGC)>(dlsym(lib, "XFreeGC"));
    auto pXDefaultVisual = reinterpret_cast<void* (*)(XDisplay*, int)>(dlsym(lib, "XDefaultVisual"));
    auto pXDefaultDepth = reinterpret_cast<int (*)(XDisplay*, int)>(dlsym(lib, "XDefaultDepth"));
    auto pXCreateImage = reinterpret_cast<XImageRaw* (*)(XDisplay*, void*, unsigned int, int, int, char*, unsigned int, unsigned int, int, int)>(dlsym(lib, "XCreateImage"));
    auto pXPutImage = reinterpret_cast<int (*)(XDisplay*, XWindow, XGC, XImageRaw*, int, int, int, int, unsigned int, unsigned int)>(dlsym(lib, "XPutImage"));
    auto pXFlush = reinterpret_cast<int (*)(XDisplay*)>(dlsym(lib, "XFlush"));
    auto pXSync = reinterpret_cast<int (*)(XDisplay*, int)>(dlsym(lib, "XSync"));
    auto pXInternAtom = reinterpret_cast<XAtom (*)(XDisplay*, const char*, int)>(dlsym(lib, "XInternAtom"));
    auto pXChangeProperty = reinterpret_cast<int (*)(XDisplay*, XWindow, XAtom, XAtom, int, int, const unsigned char*, int)>(dlsym(lib, "XChangeProperty"));

    XDisplay* dpy = pXOpenDisplay(nullptr);
    if (!dpy) {
        std::cerr << "Unable to open X11 display\n";
        dlclose(lib);
        return 1;
    }

    constexpr int kW = 320;
    constexpr int kH = 240;
    const int scr = pXDefaultScreen(dpy);
    XWindow win = pXCreateSimpleWindow(dpy, pXRootWindow(dpy, scr), 48, 48, kW, kH, 0, 0, 0);
    const char* title = "ofg-test-target-window";
    pXStoreName(dpy, win, title);
    if (pXInternAtom && pXChangeProperty) {
        XAtom utf8 = pXInternAtom(dpy, "UTF8_STRING", 0);
        XAtom net_wm_name = pXInternAtom(dpy, "_NET_WM_NAME", 0);
        if (utf8 && net_wm_name) {
            pXChangeProperty(dpy, win, net_wm_name, utf8, 8, 0 /* PropModeReplace */,
                             reinterpret_cast<const unsigned char*>(title),
                             static_cast<int>(std::strlen(title)));
        }
        XAtom net_wm_pid = pXInternAtom(dpy, "_NET_WM_PID", 0);
        XAtom cardinal = pXInternAtom(dpy, "CARDINAL", 0);
        if (net_wm_pid && cardinal) {
            unsigned long pid_val = static_cast<unsigned long>(getpid());
            pXChangeProperty(dpy, win, net_wm_pid, cardinal, 32, 0,
                             reinterpret_cast<const unsigned char*>(&pid_val), 1);
        }
    }
    pXMapWindow(dpy, win);
    if (pXSync) pXSync(dpy, 0);
    else pXFlush(dpy);

    XGC gc = pXCreateGC(dpy, win, 0, nullptr);
    void* vis = pXDefaultVisual(dpy, scr);
    const int depth = pXDefaultDepth(dpy, scr);
    std::vector<uint8_t> buf(static_cast<size_t>(kW) * kH * 4u);

    ofg::QpcClock clk;
    const uint64_t t0 = clk.now_us();
    const uint64_t period_us = static_cast<uint64_t>(1000000.0 / fps);
    uint64_t next_us = t0;
    int frame = 0;

    while (true) {
        const uint64_t now = clk.now_us();
        if (static_cast<double>(now - t0) / 1000000.0 >= seconds) break;

        for (int y = 0; y < kH; ++y) {
            for (int x = 0; x < kW; ++x) {
                const size_t i = (static_cast<size_t>(y) * kW + x) * 4u;
                buf[i + 0] = 72;  // B
                buf[i + 1] = 41;  // G
                buf[i + 2] = 26;  // R
                buf[i + 3] = 255;
            }
        }
        const int bx = (frame * 6) % (kW - 32);
        for (int y = 60; y < 180; ++y) {
            for (int x = bx; x < bx + 32; ++x) {
                const size_t i = (static_cast<size_t>(y) * kW + x) * 4u;
                buf[i + 0] = 38;
                buf[i + 1] = 115;
                buf[i + 2] = 242;
            }
        }
        for (int x = 24; x < 96; ++x) {
            for (int y = 24; y < 26; ++y) {
                const size_t i = (static_cast<size_t>(y) * kW + x) * 4u;
                buf[i + 0] = 250;
                buf[i + 1] = 250;
                buf[i + 2] = 250;
            }
        }
        XImageRaw* img = pXCreateImage(dpy, vis, static_cast<unsigned int>(depth), 2, 0,
            reinterpret_cast<char*>(buf.data()), kW, kH, 32, kW * 4);
        if (img) {
            pXPutImage(dpy, win, gc, img, 0, 0, 0, 0, kW, kH);
            img->data = nullptr;
            std::free(img);
            pXFlush(dpy);
        }

        ++frame;
        next_us += period_us;
        clk.sleep_until_us(next_us);
    }

    const double total_s = static_cast<double>(clk.now_us() - t0) / 1000000.0;
    std::cout << "ofg-test-target rendered " << frame << " frames in " << total_s << " s\n";
    pXFreeGC(dpy, gc);
    pXDestroyWindow(dpy, win);
    pXCloseDisplay(dpy);
    dlclose(lib);
    return 0;
}
