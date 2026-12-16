#pragma once

#include <cstdint>

namespace ofg {

enum class SleepWakeReason {
    DeadlineReached = 0,
    WakeHandleSignaled = 1
};

struct SleepResult {
    SleepWakeReason reason = SleepWakeReason::DeadlineReached;
    uint32_t wake_index = 0;
};

class WakeSignal {
public:
    WakeSignal();
    ~WakeSignal();

    WakeSignal(const WakeSignal&) = delete;
    WakeSignal& operator=(const WakeSignal&) = delete;

    void signal();
    void reset();
    bool is_signaled() const;
    const void* native_handle() const;

private:
#ifdef _WIN32
    void* handle_ = nullptr; // HANDLE
#else
    int pipe_fds_[2] = {-1, -1};
#endif
};

class QpcClock {
public:
    QpcClock();
    ~QpcClock();

    QpcClock(const QpcClock&) = delete;
    QpcClock& operator=(const QpcClock&) = delete;

    uint64_t now_us() const;
    void sleep_until_us(uint64_t target_us) const;
    SleepResult sleep_until_us_interruptible(
        uint64_t target_us,
        const void* const* wake_handles,
        uint32_t wake_count) const;

private:
    int64_t freq_hz_ = 1;
    void* timer_handle_ = nullptr; // HANDLE on Windows
};

} // namespace ofg
