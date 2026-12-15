#include "core/qpc_clock.h"

#include <windows.h>
#include <immintrin.h>

namespace ofg {

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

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
    uint64_t now = now_us();
    if (now >= target_us) {
        return;
    }

    constexpr uint64_t kSpinMarginUs = 250;
    if (timer_handle_ && (target_us - now) > kSpinMarginUs) {
        uint64_t wait_us = (target_us - now) - kSpinMarginUs;
        LARGE_INTEGER due{};
        // Negative relative time in 100-nanosecond intervals
        due.QuadPart = -static_cast<LONGLONG>(wait_us * 10ULL);
        if (SetWaitableTimer(static_cast<HANDLE>(timer_handle_), &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(static_cast<HANDLE>(timer_handle_), 50);
        }
    }

    const uint64_t spin_start = now_us();
    while (now_us() < target_us) {
        if (now_us() - spin_start > 1000ULL) {
            break;
        }
        _mm_pause();
    }
}

} // namespace ofg
