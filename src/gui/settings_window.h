#pragma once

#include "app/user_settings.h"
#include "gui/gui_theme.h"

#include <windows.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

namespace ofg_gui {

class SettingsWindow {
public:
    using SaveCallback = std::function<void(const ofg::UserSettings&)>;

    SettingsWindow();
    ~SettingsWindow();

    bool open(
        HWND owner,
        HINSTANCE hinst,
        HICON app_icon,
        const ofg::UserSettings& current_settings,
        SaveCallback on_save,
        bool self_test_mode = false,
        const std::string& suggested_anticheat_exe = {});

    void close();
    bool is_open() const;
    HWND hwnd() const;
    void refresh_theme();

    bool verify_self_test_state() const;
    bool add_allowed_anticheat_for_test(const std::string& exe_name);
    bool remove_allowed_anticheat_for_test(const std::string& exe_name);
    size_t allowed_anticheat_count() const;
    bool is_anticheat_allowed_for_test(const std::string& exe_name) const;
    std::string current_anticheat_input_for_test() const;
    bool is_remove_enabled_for_test() const;
    void save_and_close_for_test();

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

} // namespace ofg_gui
