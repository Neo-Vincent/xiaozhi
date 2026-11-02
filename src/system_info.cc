#include "system_info.h"

#include <unistd.h>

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
        unsigned long long total = 0, free = 0, avail = 0, buffers = 0, cached = 0;
        while (fscanf(f, "%63s %llu", name, &val) == 2) {
            if (std::strcmp(name, "MemTotal:") == 0) total = val;
            else if (std::strcmp(name, "MemFree:") == 0) free = val;
            else if (std::strcmp(name, "MemAvailable:") == 0) avail = val;
            else if (std::strcmp(name, "Buffers:") == 0) buffers = val;
            else if (std::strcmp(name, "Cached:") == 0) cached = val;
            // Skip the "kB" unit token on each line.
            char unit[16];
            fscanf(f, "%15s", unit);
        }
        fclose(f);
        double total_mb = static_cast<double>(total) / 1024.0;
        // Kernel 3.10 on the R1 has no MemAvailable. Fall back to the classic
        // "total - free - buffers - cached" instead of "total - free": the
        // latter counts the reclaimable page cache as used and made the status
        // page report ~485/490 MB permanently, which hides the real headroom.
        unsigned long long available = avail;
        if (available == 0) {
            available = free + buffers + cached;
            if (available > total) available = total;
        }
        info.mem_total_mb = total_mb;
        info.mem_used_mb = total_mb - static_cast<double>(available) / 1024.0;
    }

    // This process's resident set (/proc/self/statm: pages). Useful to watch the
    // app's own footprint (native MNN sessions dominate) while tuning memory.
    f = fopen("/proc/self/statm", "r");
    if (f != nullptr) {
        unsigned long long size_pages = 0, rss_pages = 0;
        if (fscanf(f, "%llu %llu", &size_pages, &rss_pages) == 2) {
            long page_kb = sysconf(_SC_PAGESIZE) / 1024;
            if (page_kb <= 0) page_kb = 4;
            info.app_rss_mb =
                static_cast<double>(rss_pages) * static_cast<double>(page_kb) / 1024.0;
        }
        fclose(f);
    }

    f = fopen("/proc/uptime", "r");
    if (f != nullptr) {
        double up = 0;
        if (fscanf(f, "%lf", &up) == 1) {
            info.uptime_seconds = up;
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
