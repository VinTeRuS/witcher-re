// Which CPU cores a thread may use, from each core's cpu_capacity (or, without it, maximum frequency).
#pragma once

#include <cstdint>
#include <cstdio>

namespace native {

// Bit i set: core i is not in the little cluster and has at least `percent` of the largest value. 0 = do not pin (all
// cores qualify, or nothing is known). rank[i] <= 0 = unreadable (offline core). The little cluster is the lowest one:
// by capacity only when below 65 % of the largest (SD660/665 A53 are 52-56 %, the 8 Elite's six "gold" cores about
// 80 % and not little). Frequencies cannot tell those apart, so with from_freq the lowest cluster is always left out.
inline uint64_t CoreMask(const int* rank, int n, int percent, bool from_freq) {
    int64_t lo = INT32_MAX, hi = 0;
    for (int i = 0; i < n; ++i) {
        if (rank[i] <= 0) continue;
        if (rank[i] < lo) lo = rank[i];
        if (rank[i] > hi) hi = rank[i];
    }
    const bool little = lo < hi && (from_freq || lo * 100 < hi * 65);
    uint64_t mask = 0;
    int picked = 0;
    for (int i = 0; i < n && i < 64; ++i) {
        if (rank[i] > 0 && !(little && rank[i] == lo) && rank[i] * int64_t(100) >= hi * percent) {
            mask |= 1ull << i;
            ++picked;
        }
    }
    return picked == n ? 0 : mask;
}

// Reads this device's cores; *total = how many there are.
inline uint64_t DeviceCoreMask(int percent, int* total) {
    int cap[64] = {}, freq[64] = {}, n = 0;
    auto read = [](int cpu, const char* file) {
        char path[96];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/%s", cpu, file);
        int v = 0;
        if (FILE* f = fopen(path, "r")) {
            if (fscanf(f, "%d", &v) != 1) v = 0;
            fclose(f);
        }
        return v;
    };
    for (; n < 64; ++n) {
        cap[n] = read(n, "cpu_capacity");
        freq[n] = read(n, "cpufreq/cpuinfo_max_freq");
        if (!cap[n] && !freq[n]) break;
    }
    *total = n;
    // capacities all equal or missing (some kernels report 1024 everywhere): ask the frequencies
    for (int i = 0, first = 0; i < n; ++i) {
        if (!cap[i]) continue;
        if (!first) first = cap[i];
        if (cap[i] != first) return CoreMask(cap, n, percent, false);
    }
    return CoreMask(freq, n, percent, true);
}

}  // namespace native
