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
    void* timer_handle_ = nullptr; // HANDLE
};

} // namespace ofg
