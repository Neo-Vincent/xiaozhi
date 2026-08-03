#ifndef XIAOZHI_CLI_SYSTEM_INFO_H
#define XIAOZHI_CLI_SYSTEM_INFO_H

#include <string>

namespace xzcli {

// Reads system metrics from /proc (works on Linux and Android).
struct SystemInfo {
    double cpu_percent = 0.0;   // overall CPU usage since last query
    double mem_used_mb = 0.0;
    double mem_total_mb = 0.0;
    double mem_percent = 0.0;
    double uptime_hours = 0.0;
    std::string model;          // e.g. "rk322x-box"
};

// cpu_usage callback: caller provides a function that returns current CPU usage
// percentage. The first call returns 0 (needs a delta between two samples).
class SystemMonitor {
public:
    SystemMonitor();
    ~SystemMonitor() = default;

    // Reads memory, uptime and computes CPU usage since the last call.
    SystemInfo Sample();

private:
    double ReadCpuUsage();   // percent since last call (0 on first call)
    unsigned long long last_total_ = 0;
    unsigned long long last_idle_ = 0;
    bool have_base_ = false;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_SYSTEM_INFO_H
