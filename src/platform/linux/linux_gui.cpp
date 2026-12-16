#include "app/updater.h"
#include "app/user_settings.h"
#include "core/config.h"
#include "platform/linux/linux_platform.h"
#include "platform/linux/vulkan_interpolator.h"

#include <dlfcn.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifndef OFG_VERSION_STRING
#define OFG_VERSION_STRING "0.2.0"
#endif

namespace {

using GtkWidget = void;
using GCallback = void (*)(void);

struct GtkApi {
    void* lib_gtk = nullptr;
    void* lib_gobj = nullptr;

    int (*gtk_init_check)(int*, char***) = nullptr;
    GtkWidget* (*gtk_window_new)(int) = nullptr;
    void (*gtk_window_set_title)(void*, const char*) = nullptr;
    void (*gtk_window_set_default_size)(void*, int, int) = nullptr;
    GtkWidget* (*gtk_box_new)(int, int) = nullptr;
    void (*gtk_container_add)(void*, void*) = nullptr;
    void (*gtk_container_set_border_width)(void*, unsigned int) = nullptr;
    void (*gtk_box_pack_start)(void*, void*, int, int, unsigned int) = nullptr;
    GtkWidget* (*gtk_label_new)(const char*) = nullptr;
    void (*gtk_label_set_text)(void*, const char*) = nullptr;
    GtkWidget* (*gtk_button_new_with_label)(const char*) = nullptr;
    void (*gtk_button_set_label)(void*, const char*) = nullptr;
    GtkWidget* (*gtk_entry_new)() = nullptr;
    void (*gtk_entry_set_text)(void*, const char*) = nullptr;
    const char* (*gtk_entry_get_text)(void*) = nullptr;
    GtkWidget* (*gtk_combo_box_text_new)() = nullptr;
    void (*gtk_combo_box_text_append_text)(void*, const char*) = nullptr;
    void (*gtk_combo_box_text_remove_all)(void*) = nullptr;
    void (*gtk_combo_box_set_active)(void*, int) = nullptr;
    char* (*gtk_combo_box_text_get_active_text)(void*) = nullptr;
    int (*gtk_combo_box_get_active)(void*) = nullptr;
    GtkWidget* (*gtk_check_button_new_with_label)(const char*) = nullptr;
    void (*gtk_toggle_button_set_active)(void*, int) = nullptr;
    int (*gtk_toggle_button_get_active)(void*) = nullptr;
    void (*gtk_widget_show_all)(void*) = nullptr;
    void (*gtk_main)() = nullptr;
    void (*gtk_main_quit)() = nullptr;
    unsigned long (*g_signal_connect_data)(void*, const char*, GCallback, void*, void*, int) = nullptr;
    unsigned int (*g_idle_add)(int (*)(void*), void*) = nullptr;
    void (*g_free)(void*) = nullptr;

    bool load() {
        lib_gtk = dlopen("libgtk-3.so.0", RTLD_LAZY);
        if (!lib_gtk) return false;
        lib_gobj = dlopen("libgobject-2.0.so.0", RTLD_LAZY);
        if (!lib_gobj) lib_gobj = lib_gtk;

        auto sym = [](void* h, const char* n, auto& fn) {
            fn = reinterpret_cast<std::decay_t<decltype(fn)>>(dlsym(h, n));
            return fn != nullptr;
        };
        return sym(lib_gtk, "gtk_init_check", gtk_init_check) &&
               sym(lib_gtk, "gtk_window_new", gtk_window_new) &&
               sym(lib_gtk, "gtk_window_set_title", gtk_window_set_title) &&
               sym(lib_gtk, "gtk_window_set_default_size", gtk_window_set_default_size) &&
               sym(lib_gtk, "gtk_box_new", gtk_box_new) &&
               sym(lib_gtk, "gtk_container_add", gtk_container_add) &&
               sym(lib_gtk, "gtk_container_set_border_width", gtk_container_set_border_width) &&
               sym(lib_gtk, "gtk_box_pack_start", gtk_box_pack_start) &&
               sym(lib_gtk, "gtk_label_new", gtk_label_new) &&
               sym(lib_gtk, "gtk_label_set_text", gtk_label_set_text) &&
               sym(lib_gtk, "gtk_button_new_with_label", gtk_button_new_with_label) &&
               sym(lib_gtk, "gtk_button_set_label", gtk_button_set_label) &&
               sym(lib_gtk, "gtk_entry_new", gtk_entry_new) &&
               sym(lib_gtk, "gtk_entry_set_text", gtk_entry_set_text) &&
               sym(lib_gtk, "gtk_entry_get_text", gtk_entry_get_text) &&
               sym(lib_gtk, "gtk_combo_box_text_new", gtk_combo_box_text_new) &&
               sym(lib_gtk, "gtk_combo_box_text_append_text", gtk_combo_box_text_append_text) &&
               sym(lib_gtk, "gtk_combo_box_text_remove_all", gtk_combo_box_text_remove_all) &&
               sym(lib_gtk, "gtk_combo_box_set_active", gtk_combo_box_set_active) &&
               sym(lib_gtk, "gtk_combo_box_text_get_active_text", gtk_combo_box_text_get_active_text) &&
               sym(lib_gtk, "gtk_combo_box_get_active", gtk_combo_box_get_active) &&
               sym(lib_gtk, "gtk_check_button_new_with_label", gtk_check_button_new_with_label) &&
               sym(lib_gtk, "gtk_toggle_button_set_active", gtk_toggle_button_set_active) &&
               sym(lib_gtk, "gtk_toggle_button_get_active", gtk_toggle_button_get_active) &&
               sym(lib_gtk, "gtk_widget_show_all", gtk_widget_show_all) &&
               sym(lib_gtk, "gtk_main", gtk_main) &&
               sym(lib_gtk, "gtk_main_quit", gtk_main_quit) &&
               sym(lib_gobj, "g_signal_connect_data", g_signal_connect_data) &&
               sym(lib_gobj, "g_idle_add", g_idle_add) &&
               sym(lib_gobj, "g_free", g_free);
    }

    ~GtkApi() {
        if (lib_gobj && lib_gobj != lib_gtk) dlclose(lib_gobj);
        if (lib_gtk) dlclose(lib_gtk);
    }
};

struct AppUiState {
    GtkApi* gtk = nullptr;
    GtkWidget* status_lbl = nullptr;
    GtkWidget* win_combo = nullptr;
    GtkWidget* filter_entry = nullptr;
    GtkWidget* rate_combo = nullptr;
    GtkWidget* quality_combo = nullptr;
    GtkWidget* fps_chk = nullptr;
    GtkWidget* start_btn = nullptr;
    std::vector<ofg::LinuxWindowEntry> windows;
    ofg::LinuxLiveSessionController ctrl;
    std::thread worker;
    std::thread check_worker;
    std::atomic<bool> running{false};
    std::atomic<bool> closing{false};
};

struct IdleMsgPayload {
    AppUiState* st = nullptr;
    std::string status;
    std::string btn_label;
};

int apply_idle_msg_cb(void* data) {
    std::unique_ptr<IdleMsgPayload> payload(static_cast<IdleMsgPayload*>(data));
    if (!payload || !payload->st || payload->st->closing.load()) return 0;
    if (payload->st->status_lbl && !payload->status.empty()) {
        payload->st->gtk->gtk_label_set_text(payload->st->status_lbl, payload->status.c_str());
    }
    if (payload->st->start_btn && !payload->btn_label.empty()) {
        payload->st->gtk->gtk_button_set_label(payload->st->start_btn, payload->btn_label.c_str());
    }
    return 0; // G_SOURCE_REMOVE
}

void post_ui_update(AppUiState* st, std::string status, std::string btn_label = {}) {
    if (!st || st->closing.load()) return;
    auto* payload = new IdleMsgPayload{st, std::move(status), std::move(btn_label)};
    st->gtk->g_idle_add(apply_idle_msg_cb, payload);
}

void populate_windows_combo(AppUiState* st) {
    st->gtk->gtk_combo_box_text_remove_all(st->win_combo);
    st->windows = ofg::enumerate_linux_windows();
    if (st->windows.empty()) {
        st->gtk->gtk_combo_box_text_append_text(st->win_combo, "(No viewable X11 windows)");
        st->gtk->gtk_combo_box_set_active(st->win_combo, 0);
        return;
    }
    for (const auto& w : st->windows) {
        std::ostringstream oss;
        oss << w.title << " (" << w.width << "x" << w.height << ")";
        if (!w.exe_name.empty()) oss << " [" << w.exe_name << "]";
        st->gtk->gtk_combo_box_text_append_text(st->win_combo, oss.str().c_str());
    }
    st->gtk->gtk_combo_box_set_active(st->win_combo, 0);
}

void refresh_windows_cb(void*, AppUiState* st) {
    populate_windows_combo(st);
    if (st->windows.empty()) {
        st->gtk->gtk_label_set_text(st->status_lbl, "No viewable X11 windows found.");
    } else {
        st->gtk->gtk_label_set_text(st->status_lbl, "Refreshed window list.");
    }
}

void sys_check_cb(void*, AppUiState* st) {
    st->gtk->gtk_label_set_text(st->status_lbl, "Running Vulkan system check...");
    if (st->check_worker.joinable()) st->check_worker.join();
    st->check_worker = std::thread([st]() {
        ofg::LinuxSystemCheckOptions opts{};
        opts.app_cfg.rate.auto_display_hz = true;
        const auto rep = ofg::run_linux_system_check(opts);
        std::ostringstream oss;
        oss << ofg::linux_verdict_label(rep.overall) << " | " << rep.gpu_name
            << " (" << rep.display_width << "x" << rep.display_height << " @ " << rep.display_hz << " Hz)\n"
            << rep.pipeline_note << " (" << rep.cycle_ms << " ms @ " << rep.probe_width << "x" << rep.probe_height << ")";
        post_ui_update(st, oss.str());
    });
}

void toggle_start_cb(void*, AppUiState* st) {
    if (st->running.load()) {
        st->ctrl.request_stop();
        st->gtk->gtk_label_set_text(st->status_lbl, "Stopping...");
        return;
    }
    const char* ftxt = st->gtk->gtk_entry_get_text(st->filter_entry);
    std::string filt = ftxt ? ftxt : "";
    uint64_t wid = 0;
    if (!filt.empty()) {
        ofg::LinuxWindowEntry m{};
        if (ofg::find_linux_window_by_query(filt, m)) wid = m.window_id;
    } else {
        const int idx = st->gtk->gtk_combo_box_get_active(st->win_combo);
        if (idx >= 0 && static_cast<size_t>(idx) < st->windows.size()) {
            wid = st->windows[static_cast<size_t>(idx)].window_id;
        }
    }
    if (wid == 0) {
        st->gtk->gtk_label_set_text(st->status_lbl, "Select a window or enter a title filter.");
        return;
    }

    ofg::LinuxLiveSessionOptions sopts{};
    sopts.target_window_id = wid;
    sopts.show_fps_overlay = (st->gtk->gtk_toggle_button_get_active(st->fps_chk) != 0);
    if (char* r = st->gtk->gtk_combo_box_text_get_active_text(st->rate_combo)) {
        ofg::parse_target_fps_mode(r, sopts.app_cfg.rate);
        st->gtk->g_free(r);
    }
    if (char* q = st->gtk->gtk_combo_box_text_get_active_text(st->quality_combo)) {
        ofg::parse_quality_preset(q, sopts.app_cfg.quality);
        st->gtk->g_free(q);
    }

    st->ctrl.reset();
    st->running.store(true);
    st->gtk->gtk_button_set_label(st->start_btn, "Stop Frame Generation");
    st->gtk->gtk_label_set_text(st->status_lbl, "Running Vulkan frame generation...");
    if (st->worker.joinable()) st->worker.join();
    st->worker = std::thread([st, sopts]() {
        std::string msg;
        try {
            const auto stats = ofg::run_linux_live_session(sopts, &st->ctrl);
            std::ostringstream oss;
            oss << "Stopped (" << stats.exit_reason << ") | Captured: " << stats.captured_frames
                << " | Presented: " << stats.presented_frames;
            msg = oss.str();
        } catch (const std::exception& ex) {
            msg = std::string("Error: ") + ex.what();
        } catch (...) {
            msg = "Error: unexpected session failure";
        }
        st->running.store(false);
        post_ui_update(st, msg, "Start Frame Generation");
    });
}

void destroy_cb(void*, AppUiState* st) {
    st->closing.store(true);
    st->ctrl.request_stop();
    if (st->worker.joinable()) st->worker.join();
    if (st->check_worker.joinable()) st->check_worker.join();
    st->gtk->gtk_main_quit();
}

} // namespace

int main(int argc, char** argv) {
    bool self_test = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--self-test-gui") self_test = true;
    }

    if (self_test) {
        // Verify Vulkan + Settings + Community Profiles + Pacer bootstrap cleanly even in headless CI
        const auto settings = ofg::load_user_settings(ofg::default_settings_path());
        const auto comm = ofg::load_community_profiles(ofg::default_community_profiles_dir());
        (void)settings;
        (void)comm;
        ofg::LinuxSystemCheckOptions opts{};
        opts.app_cfg.force_warp = (std::getenv("OFG_FORCE_WARP") != nullptr);
        opts.run_pipeline_probe = false;
        const auto rep = ofg::run_linux_system_check(opts);
        if (rep.gpu_verdict == ofg::LinuxCheckVerdict::Fail) {
            std::cerr << "GUI self-test failed: " << rep.gpu_note << "\n";
            return 1;
        }
        std::cout << "OpenFrameGen Linux GUI self-test passed (" << rep.gpu_name << ")\n";
        return 0;
    }

    GtkApi gtk;
    if (!gtk.load() || !gtk.gtk_init_check(&argc, &argv)) {
        std::cerr << "GTK3 display unavailable. Use the CLI (open-framegen --help) on headless/Wayland-only sessions.\n";
        return 1;
    }

    AppUiState st{};
    st.gtk = &gtk;

    GtkWidget* win = gtk.gtk_window_new(0);
    std::string title = std::string("OpenFrameGen v") + OFG_VERSION_STRING;
    gtk.gtk_window_set_title(win, title.c_str());
    gtk.gtk_window_set_default_size(win, 480, 340);
    gtk.gtk_container_set_border_width(win, 14);

    GtkWidget* vbox = gtk.gtk_box_new(1 /* GTK_ORIENTATION_VERTICAL */, 8);
    gtk.gtk_container_add(win, vbox);

    st.win_combo = gtk.gtk_combo_box_text_new();
    populate_windows_combo(&st);
    gtk.gtk_box_pack_start(vbox, st.win_combo, 0, 0, 0);

    st.filter_entry = gtk.gtk_entry_new();
    gtk.gtk_box_pack_start(vbox, st.filter_entry, 0, 0, 0);

    st.rate_combo = gtk.gtk_combo_box_text_new();
    for (const char* r : {"Auto", "120", "144", "165", "240", "2x", "3x"}) {
        gtk.gtk_combo_box_text_append_text(st.rate_combo, r);
    }
    gtk.gtk_combo_box_set_active(st.rate_combo, 0);
    gtk.gtk_box_pack_start(vbox, st.rate_combo, 0, 0, 0);

    st.quality_combo = gtk.gtk_combo_box_text_new();
    for (const char* q : {"Auto", "Quality", "Balanced", "Performance"}) {
        gtk.gtk_combo_box_text_append_text(st.quality_combo, q);
    }
    gtk.gtk_combo_box_set_active(st.quality_combo, 0);
    gtk.gtk_box_pack_start(vbox, st.quality_combo, 0, 0, 0);

    st.fps_chk = gtk.gtk_check_button_new_with_label("Show FPS HUD");
    gtk.gtk_box_pack_start(vbox, st.fps_chk, 0, 0, 0);

    st.start_btn = gtk.gtk_button_new_with_label("Start Frame Generation");
    GtkWidget* chk_btn = gtk.gtk_button_new_with_label("System Check");
    GtkWidget* ref_btn = gtk.gtk_button_new_with_label("Refresh Windows");
    gtk.gtk_box_pack_start(vbox, st.start_btn, 0, 0, 0);
    gtk.gtk_box_pack_start(vbox, chk_btn, 0, 0, 0);
    gtk.gtk_box_pack_start(vbox, ref_btn, 0, 0, 0);

    st.status_lbl = gtk.gtk_label_new("Ready (Vulkan compute)");
    gtk.gtk_box_pack_start(vbox, st.status_lbl, 0, 0, 4);

    gtk.g_signal_connect_data(st.start_btn, "clicked", reinterpret_cast<GCallback>(toggle_start_cb), &st, nullptr, 0);
    gtk.g_signal_connect_data(chk_btn, "clicked", reinterpret_cast<GCallback>(sys_check_cb), &st, nullptr, 0);
    gtk.g_signal_connect_data(ref_btn, "clicked", reinterpret_cast<GCallback>(refresh_windows_cb), &st, nullptr, 0);
    gtk.g_signal_connect_data(win, "destroy", reinterpret_cast<GCallback>(destroy_cb), &st, nullptr, 0);

    gtk.gtk_widget_show_all(win);
    gtk.gtk_main();
    return 0;
}
