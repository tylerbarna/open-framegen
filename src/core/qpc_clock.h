#pragma once

#include <cstdint>

namespace ofg {

class QpcClock {
public:
    QpcClock();
    ~QpcClock();

    QpcClock(const QpcClock&) = delete;
    QpcClock& operator=(const QpcClock&) = delete;

    uint64_t now_us() const;
    void sleep_until_us(uint64_t target_us) const;

private:
    int64_t freq_hz_ = 1;
    void* timer_handle_ = nullptr; // HANDLE
};

} // namespace ofg
