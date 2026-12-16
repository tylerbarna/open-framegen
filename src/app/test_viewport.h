#pragma once

#include <d3d11.h>
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ofg {

enum class TestSceneKind {
    MotionGrid2D = 0,
    Parallax2D = 1,
    Orbital3D = 2,
    Corridor3D = 3
};

enum class TestHudKind {
    None = 0,
    Shooter = 1,
    ActionRpg = 2,
    OpenWorld = 3,
    Platformer = 4,
    Moba = 5
};

struct TestViewportConfig {
    double source_fps = 60.0;
    bool cycle_fps = false;
    bool simulate_cuts = false;
    bool borderless_fullscreen = false;
    TestSceneKind scene = TestSceneKind::Orbital3D;
    TestHudKind hud = TestHudKind::Shooter;
    bool force_warp = false;
    int adapter_index = -1;
    std::string adapter_filter;
    RECT windowed_bounds{80, 80, 1040, 680};
    std::function<void()> on_closed;
    std::function<void()> on_toggle_bypass;
    std::function<void(bool)> on_fullscreen_changed;
};

class TestViewport {
public:
    TestViewport() = default;
    ~TestViewport();

    TestViewport(const TestViewport&) = delete;
    TestViewport& operator=(const TestViewport&) = delete;

    // Launches the viewport window on a dedicated D3D11 thread and waits until HWND is created.
    bool start(const TestViewportConfig& cfg);
    void stop();

    void update_config(const TestViewportConfig& cfg);
    TestViewportConfig config() const;

    bool is_running() const { return running_.load(); }
    HWND hwnd() const { return hwnd_.load(); }
    double measured_source_fps() const { return measured_fps_.load(); }
    double active_target_source_fps() const { return active_target_fps_.load(); }
    uint64_t rendered_frames() const { return rendered_frames_.load(); }

    // Offscreen render helper for unit/CI testing (WARP or hardware D3D11).
    static std::vector<uint8_t> render_offscreen_frame_for_test(
        uint32_t width,
        uint32_t height,
        TestSceneKind scene,
        TestHudKind hud,
        float time_sec,
        bool force_warp = true);

private:
    struct ReadyState {
        std::mutex mu;
        std::condition_variable cv;
        bool ready = false;
        bool ok = false;
    };

    void thread_main(TestViewportConfig initial_cfg, std::shared_ptr<ReadyState> ready_state);

    mutable std::mutex cfg_mu_;
    TestViewportConfig cfg_{};
    std::atomic<bool> cfg_dirty_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<HWND> hwnd_{nullptr};
    std::atomic<double> measured_fps_{0.0};
    std::atomic<double> active_target_fps_{60.0};
    std::atomic<uint64_t> rendered_frames_{0};
    HANDLE stop_event_ = nullptr;
    std::thread worker_;
};

} // namespace ofg
