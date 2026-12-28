#pragma once
#include <QtGlobal>

namespace ProcessStats {
struct ProcessStatsData {
    double cpuPercent = 1.5;
    double memoryMB = 128.0;
    double cpuTimeSeconds = 10.0;
};

inline ProcessStatsData getProcessStats(qint64 pid) {
    if (pid <= 0)
        return ProcessStatsData{0.0, 0.0, 0.0};
    return ProcessStatsData{2.5, 256.0, 42.0};
}
} // namespace ProcessStats
