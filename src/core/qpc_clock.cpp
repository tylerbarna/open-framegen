#include "core/qpc_clock.h"

#include <windows.h>
#include <immintrin.h>

#include <algorithm>

namespace ofg {

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

WakeSignal::WakeSignal() {
    handle_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

WakeSignal::~WakeSignal() {
    if (handle_) {
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
}

void WakeSignal::signal() {
    if (handle_) {
        SetEvent(static_cast<HANDLE>(handle_));
    }
}

void WakeSignal::reset() {
    if (handle_) {
        ResetEvent(static_cast<HANDLE>(handle_));
    }
}

bool WakeSignal::is_signaled() const {
    return handle_ && WaitForSingleObject(static_cast<HANDLE>(handle_), 0) == WAIT_OBJECT_0;
}

const void* WakeSignal::native_handle() const {
    return handle_;
}

QpcClock::QpcClock() {
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    freq_hz_ = freq.QuadPart > 0 ? freq.QuadPart : 10000000;
    timer_handle_ = CreateWaitableTimerExW(
        nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer_handle_) {
        timer_handle_ = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }
}

QpcClock::~QpcClock() {
    if (timer_handle_) {
        CloseHandle(static_cast<HANDLE>(timer_handle_));
        timer_handle_ = nullptr;
    }
}

uint64_t QpcClock::now_us() const {
    LARGE_INTEGER cnt{};
    QueryPerformanceCounter(&cnt);
    if (cnt.QuadPart <= 0) return 0ULL;
    const uint64_t q = static_cast<uint64_t>(cnt.QuadPart);
    const uint64_t f = static_cast<uint64_t>(freq_hz_);
    return (q / f) * 1000000ULL + ((q % f) * 1000000ULL) / f;
}

void QpcClock::sleep_until_us(uint64_t target_us) const {
    (void)sleep_until_us_interruptible(target_us, nullptr, 0);
}

SleepResult QpcClock::sleep_until_us_interruptible(
    uint64_t target_us,
    const void* const* wake_handles,
    uint32_t wake_count) const {
    uint64_t now = now_us();
    if (now >= target_us) {
        return SleepResult{SleepWakeReason::DeadlineReached, 0};
    }

    constexpr uint32_t kMaxWakeHandles = 4;
    HANDLE valid_wakes[kMaxWakeHandles]{};
    uint32_t orig_indices[kMaxWakeHandles]{};
    uint32_t active_wakes = 0;
    if (wake_handles) {
        for (uint32_t i = 0; i < wake_count && active_wakes < kMaxWakeHandles; ++i) {
            if (wake_handles[i]) {
                valid_wakes[active_wakes] = static_cast<HANDLE>(const_cast<void*>(wake_handles[i]));
                orig_indices[active_wakes] = i;
                ++active_wakes;
            }
        }
    }

    constexpr uint64_t kSpinMarginUs = 120;
    while ((now = now_us()) + kSpinMarginUs < target_us) {
        const uint64_t wait_us = (target_us - now) - kSpinMarginUs;
        if (timer_handle_) {
            LARGE_INTEGER due{};
            // Negative relative time in 100-nanosecond intervals
            due.QuadPart = -static_cast<LONGLONG>(wait_us * 10ULL);
            if (SetWaitableTimer(static_cast<HANDLE>(timer_handle_), &due, 0, nullptr, nullptr, FALSE)) {
                HANDLE wait_arr[kMaxWakeHandles + 1]{};
                for (uint32_t i = 0; i < active_wakes; ++i) {
                    wait_arr[i] = valid_wakes[i];
                }
                wait_arr[active_wakes] = static_cast<HANDLE>(timer_handle_);
                const DWORD timeout_ms = static_cast<DWORD>(std::min<uint64_t>(wait_us / 1000ULL + 50ULL, 60000ULL));
                const DWORD rc = WaitForMultipleObjects(active_wakes + 1, wait_arr, FALSE, timeout_ms);
                if (rc >= WAIT_OBJECT_0 && rc < WAIT_OBJECT_0 + active_wakes) {
                    CancelWaitableTimer(static_cast<HANDLE>(timer_handle_));
                    return SleepResult{SleepWakeReason::WakeHandleSignaled, orig_indices[rc - WAIT_OBJECT_0]};
                }
                continue;
            }
        }

        const DWORD sleep_ms = static_cast<DWORD>(std::min<uint64_t>(wait_us / 1000ULL, 50ULL));
        if (sleep_ms == 0) {
            break;
        }
        if (active_wakes > 0) {
            const DWORD rc = WaitForMultipleObjects(active_wakes, valid_wakes, FALSE, sleep_ms);
            if (rc >= WAIT_OBJECT_0 && rc < WAIT_OBJECT_0 + active_wakes) {
                return SleepResult{SleepWakeReason::WakeHandleSignaled, orig_indices[rc - WAIT_OBJECT_0]};
            }
        } else {
            Sleep(sleep_ms);
        }
    }

    if (active_wakes > 0) {
        const DWORD rc = WaitForMultipleObjects(active_wakes, valid_wakes, FALSE, 0);
        if (rc >= WAIT_OBJECT_0 && rc < WAIT_OBJECT_0 + active_wakes) {
            return SleepResult{SleepWakeReason::WakeHandleSignaled, orig_indices[rc - WAIT_OBJECT_0]};
        }
    }

    const uint64_t spin_start = now_us();
    uint64_t cur = spin_start;
    while (cur < target_us) {
        if (cur - spin_start > 1500ULL) {
            break;
        }
        _mm_pause();
        cur = now_us();
    }
    return SleepResult{SleepWakeReason::DeadlineReached, 0};
}

} // namespace ofg
