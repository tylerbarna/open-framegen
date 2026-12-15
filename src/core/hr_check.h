#pragma once

#include <sstream>
#include <stdexcept>
#include <string>
#include <windows.h>

namespace ofg {

inline std::string format_hr(HRESULT hr) {
    std::ostringstream oss;
    oss << "0x" << std::hex << static_cast<unsigned long>(hr);
    return oss.str();
}

inline void throw_if_failed(HRESULT hr, const char* context) {
    if (FAILED(hr)) {
        throw std::runtime_error(std::string(context) + " (HRESULT=" + format_hr(hr) + ")");
    }
}

} // namespace ofg
