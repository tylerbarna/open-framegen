#pragma once

#include "app/user_settings.h"
#include "gui/gui_theme.h"

#include <windows.h>

#include <functional>
#include <memory>
#include <string>

namespace ofg_gui {

class TestWindow {
public:
    using ApplyCallback = std::function<void(const ofg::UserSettings& updated)>;

    TestWindow();
    ~TestWindow();

    TestWindow(const TestWindow&) = delete;
    TestWindow& operator=(const TestWindow&) = delete;

    bool open(
        HWND owner_hwnd,
        HINSTANCE hinst,
        HICON app_icon,
        const ofg::UserSettings& initial_settings,
        ApplyCallback on_apply,
        bool self_test_mode = false);

    void close();
    void stop_test_session();
    void sync_settings(const ofg::UserSettings& s);
    void refresh_theme();

    bool is_open() const;
    bool is_test_running() const;
    bool is_advanced_mode() const;
    void set_advanced_mode(bool adv);
    std::string selected_target_fps_mode() const;
    void apply_to_main();
    bool toggle_neural();  // clicks the switch and returns its new state
    bool verify_self_test_state() const;
    HWND hwnd() const;

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

} // namespace ofg_gui
