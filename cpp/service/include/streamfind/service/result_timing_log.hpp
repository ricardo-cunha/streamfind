#pragma once

#include "streamfind/service/service_protocol.hpp"

#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>

namespace streamfind::service::detail {

inline bool result_timing_log_enabled() noexcept {
    const auto *path = std::getenv("STREAMFIND_RESULT_TIMING_LOG");
    return path != nullptr && *path != '\0';
}

inline void append_result_timing_log(const Json &record) noexcept {
    const auto *path = std::getenv("STREAMFIND_RESULT_TIMING_LOG");
    if (!result_timing_log_enabled()) return;
    static std::mutex log_mutex;
    try {
        std::lock_guard lock(log_mutex);
        std::ofstream output(path, std::ios::app);
        if (output) output << record.dump() << '\n';
    } catch (...) {
    }
}

}  // namespace streamfind::service::detail
