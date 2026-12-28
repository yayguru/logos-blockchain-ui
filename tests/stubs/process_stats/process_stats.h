#pragma once
#include <cstdint>

namespace ProcessStats {
struct ProcessStatsData {
    double memoryMB = 0.0;
    double cpuTimeSeconds = 0.0;
    double cpuPercent = 0.0;
};
inline ProcessStatsData getProcessStats(int64_t /*pid*/) {
    return {};
}
} // namespace ProcessStats
