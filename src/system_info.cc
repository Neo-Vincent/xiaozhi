#include "system_info.h"

#include <cstdio>
#include <cstring>

namespace xzcli {

namespace {
unsigned long long ReadUll(FILE* f) {
    // Reads the first unsigned long long on the current line.
    char line[512];
    if (fgets(line, sizeof(line), f) == nullptr) {
        return 0;
    }
    unsigned long long v = 0;
    int n = 0;
    if (sscanf(line, " %llu %n", &v, &n) < 1) {
        return 0;
    }
    (void)n;
    return v;
}
}  // namespace

SystemMonitor::SystemMonitor() {
    // Seed the baseline so the first Sample() returns a meaningful value.
    Sample();
}

double SystemMonitor::ReadCpuUsage() {
    FILE* f = fopen("/proc/stat", "r");
    if (f == nullptr) {
        return 0.0;
    }
    char line[512];
    unsigned long long user = 0, nice = 0, system = 0, idle = 0, iowait = 0,
                       irq = 0, softirq = 0, steal = 0;
    if (fgets(line, sizeof(line), f) == nullptr) {
        fclose(f);
        return 0.0;
    }
    if (sscanf(line, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
               &user, &nice, &system, &idle, &iowait, &irq, &softirq, &steal) < 4) {
        fclose(f);
        return 0.0;
    }
    fclose(f);

    unsigned long long idle_all = idle + iowait;
    unsigned long long total = user + nice + system + idle + iowait + irq + softirq + steal;

    if (!have_base_) {
        last_total_ = total;
        last_idle_ = idle_all;
        have_base_ = true;
        return 0.0;
    }
    unsigned long long dt = total - last_total_;
    unsigned long long di = idle_all - last_idle_;
    last_total_ = total;
    last_idle_ = idle_all;
    if (dt == 0) {
        return 0.0;
    }
    double busy = static_cast<double>(dt - di) / static_cast<double>(dt) * 100.0;
    if (busy < 0) busy = 0;
    if (busy > 100) busy = 100;
    return busy;
}

SystemInfo SystemMonitor::Sample() {
    SystemInfo info;
    info.cpu_percent = ReadCpuUsage();

    FILE* f = fopen("/proc/meminfo", "r");
    if (f != nullptr) {
        char name[64];
        unsigned long long val;
        unsigned long long total = 0, free = 0, avail = 0;
        while (fscanf(f, "%63s %llu", name, &val) == 2) {
            if (std::strcmp(name, "MemTotal:") == 0) total = val;
            else if (std::strcmp(name, "MemFree:") == 0) free = val;
            else if (std::strcmp(name, "MemAvailable:") == 0) avail = val;
            // Skip the "kB" unit token on each line.
            char unit[16];
            fscanf(f, "%15s", unit);
        }
        fclose(f);
        double total_mb = static_cast<double>(total) / 1024.0;
        double free_mb = static_cast<double>(avail ? avail : free) / 1024.0;
        info.mem_total_mb = total_mb;
        info.mem_used_mb = total_mb - free_mb;
        if (total_mb > 0) {
            info.mem_percent = info.mem_used_mb / total_mb * 100.0;
        }
    }

    f = fopen("/proc/uptime", "r");
    if (f != nullptr) {
        double up = 0;
        if (fscanf(f, "%lf", &up) == 1) {
            info.uptime_hours = up / 3600.0;
        }
        fclose(f);
    }

    f = fopen("/proc/device-tree/model", "r");
    if (f != nullptr) {
        char buf[256] = {0};
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        if (n > 0) {
            info.model = std::string(buf, n);
        }
    }
    return info;
}

}  // namespace xzcli
