#include "core/qpc_clock.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
#include <immintrin.h>
#endif

namespace ofg {

namespace {

inline void cpu_relax() {
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
    _mm_pause();
#elif defined(__aarch64__) || defined(_M_ARM64)
    asm volatile("yield" ::: "memory");
#else
    struct timespec ts{0, 1000};
    nanosleep(&ts, nullptr);
#endif
}

bool set_nonblock_cloexec(int fd) {
    if (fd < 0) return false;
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    int fdflags = fcntl(fd, F_GETFD, 0);
    if (fdflags >= 0) {
        fcntl(fd, F_SETFD, fdflags | FD_CLOEXEC);
    }
    return true;
}

} // namespace

WakeSignal::WakeSignal() {
    if (pipe(pipe_fds_) == 0) {
        set_nonblock_cloexec(pipe_fds_[0]);
        set_nonblock_cloexec(pipe_fds_[1]);
    }
}

WakeSignal::~WakeSignal() {
    if (pipe_fds_[0] >= 0) {
        close(pipe_fds_[0]);
        pipe_fds_[0] = -1;
    }
    if (pipe_fds_[1] >= 0) {
        close(pipe_fds_[1]);
        pipe_fds_[1] = -1;
    }
}

void WakeSignal::signal() {
    if (pipe_fds_[1] < 0) return;
    const uint8_t byte = 1;
    ssize_t rc = 0;
    do {
        rc = write(pipe_fds_[1], &byte, 1);
    } while (rc < 0 && errno == EINTR);
}

void WakeSignal::reset() {
    if (pipe_fds_[0] < 0) return;
    uint8_t buf[64]{};
    for (;;) {
        const ssize_t rc = read(pipe_fds_[0], buf, sizeof(buf));
        if (rc <= 0) break;
    }
}

bool WakeSignal::is_signaled() const {
    if (pipe_fds_[0] < 0) return false;
    struct pollfd pfd{};
    pfd.fd = pipe_fds_[0];
    pfd.events = POLLIN;
    const int rc = poll(&pfd, 1, 0);
    return rc > 0 && (pfd.revents & POLLIN) != 0;
}

const void* WakeSignal::native_handle() const {
    return (pipe_fds_[0] >= 0) ? static_cast<const void*>(&pipe_fds_[0]) : nullptr;
}

QpcClock::QpcClock() {
    freq_hz_ = 1000000LL;
}

QpcClock::~QpcClock() = default;

uint64_t QpcClock::now_us() const {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    if (ts.tv_sec < 0) return 0ULL;
    return static_cast<uint64_t>(ts.tv_sec) * 1000000ULL +
           static_cast<uint64_t>(ts.tv_nsec) / 1000ULL;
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
    std::array<struct pollfd, kMaxWakeHandles> pfds{};
    std::array<uint32_t, kMaxWakeHandles> orig_indices{};
    uint32_t active_wakes = 0;

    if (wake_handles) {
        for (uint32_t i = 0; i < wake_count && active_wakes < kMaxWakeHandles; ++i) {
            if (wake_handles[i]) {
                const int fd = *static_cast<const int*>(wake_handles[i]);
                if (fd >= 0) {
                    pfds[active_wakes].fd = fd;
                    pfds[active_wakes].events = POLLIN;
                    pfds[active_wakes].revents = 0;
                    orig_indices[active_wakes] = i;
                    ++active_wakes;
                }
            }
        }
    }

#ifdef __APPLE__
    constexpr uint64_t kSpinMarginUs = 350ULL;
#else
    constexpr uint64_t kSpinMarginUs = 250ULL;
#endif

    while ((now = now_us()) + kSpinMarginUs < target_us) {
        const uint64_t wait_us = (target_us - now) - kSpinMarginUs;
        if (active_wakes > 0) {
            if (wait_us < 1500ULL) {
                break;
            }
            const int timeout_ms = static_cast<int>(std::min<uint64_t>(wait_us / 1000ULL, 5000ULL));
            for (uint32_t i = 0; i < active_wakes; ++i) {
                pfds[i].revents = 0;
            }
            const int rc = poll(pfds.data(), active_wakes, timeout_ms);
            if (rc > 0) {
                for (uint32_t i = 0; i < active_wakes; ++i) {
                    if (pfds[i].revents & (POLLIN | POLLERR | POLLHUP)) {
                        return SleepResult{SleepWakeReason::WakeHandleSignaled, orig_indices[i]};
                    }
                }
            }
            continue;
        }

#ifdef __linux__
        const uint64_t wake_target_us = target_us - kSpinMarginUs;
        struct timespec abs_ts{};
        abs_ts.tv_sec = static_cast<time_t>(wake_target_us / 1000000ULL);
        abs_ts.tv_nsec = static_cast<long>((wake_target_us % 1000000ULL) * 1000ULL);
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &abs_ts, nullptr);
        break;
#else
        const uint64_t sleep_us = std::min<uint64_t>(wait_us, 50000ULL);
        struct timespec rel_ts{};
        rel_ts.tv_sec = static_cast<time_t>(sleep_us / 1000000ULL);
        rel_ts.tv_nsec = static_cast<long>((sleep_us % 1000000ULL) * 1000ULL);
        nanosleep(&rel_ts, nullptr);
#endif
    }

    if (active_wakes > 0) {
        for (uint32_t i = 0; i < active_wakes; ++i) {
            pfds[i].revents = 0;
        }
        const int rc = poll(pfds.data(), active_wakes, 0);
        if (rc > 0) {
            for (uint32_t i = 0; i < active_wakes; ++i) {
                if (pfds[i].revents & (POLLIN | POLLERR | POLLHUP)) {
                    return SleepResult{SleepWakeReason::WakeHandleSignaled, orig_indices[i]};
                }
            }
        }
    }

    const uint64_t spin_start = now_us();
    while (now_us() < target_us) {
        if (now_us() - spin_start > 1500ULL) {
            break;
        }
        cpu_relax();
    }
    return SleepResult{SleepWakeReason::DeadlineReached, 0};
}

} // namespace ofg
