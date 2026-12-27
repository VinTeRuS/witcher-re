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

// The main thread's cores under the clocks the system allows right now (a thermal limiter cuts scaling_max_freq).
// speed[i]: allowed speed of core i, 0 = unknown. base: its cores when nothing is limited; fast: every non-little
// core; now: what it has. When the top cluster has become slower than another fast one, it leaves the top cluster
// and may use the fastest of the others; 5 % margins both ways keep it from flipping. No data: base.
inline uint64_t MainCores(const int* rank, const int64_t* speed, int n, uint64_t base, uint64_t fast, uint64_t now) {
    int hi = 0;
    for (int i = 0; i < n; ++i)
        if (rank[i] > hi) hi = rank[i];
    uint64_t top = 0;
    int64_t top_speed = 0, other_speed = 0;
    for (int i = 0; i < n && i < 64; ++i) {
        if (hi > 0 && rank[i] == hi) {
            top |= 1ull << i;
            if (speed[i] > top_speed) top_speed = speed[i];
        } else if (fast >> i & 1) {
            if (speed[i] > other_speed) other_speed = speed[i];
        }
    }
    if (!top_speed || !other_speed || top_speed * 100 >= other_speed * (now == base ? 95 : 105)) return base;
    uint64_t mask = base & ~top;
    for (int i = 0; i < n && i < 64; ++i)
        if ((fast & ~top) >> i & 1 && speed[i] == other_speed) mask |= 1ull << i;
    return mask;
}

// Speed of a core allowed to clock up to `khz`: with capacities, per-clock speed is capacity / maximum clock; without
// them the clock is all there is to compare.
inline int64_t AllowedSpeed(int64_t khz, int cap, int max_khz, bool from_freq) {
    if (from_freq) return khz;
    return max_khz > 0 ? khz * cap / max_khz : 0;
}

inline int ReadCpu(int cpu, const char* file) {
    char path[96];
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/%s", cpu, file);
    int v = 0;
    if (FILE* f = fopen(path, "r")) {
        if (fscanf(f, "%d", &v) != 1) v = 0;
        fclose(f);
    }
    return v;
}

// Whether the light DXVK threads (submit, queue, frame) are pinned to the non-little cores (CoreMask at 0 %). With two
// of those (2x A78 + 6x A55) the main thread, d3d-queue and dxvk-cs already fill them: the rest is the scheduler's.
inline bool PinLightThreads(uint64_t fast) { return __builtin_popcountll(fast) > 2; }

struct Cores {
    int cap[64] = {}, freq[64] = {}, n = 0;
    bool from_freq = true;  // capacities all equal or missing (some kernels report 1024 everywhere): ask the frequencies
    const int* rank() const { return from_freq ? freq : cap; }
};

inline Cores ReadCores() {
    Cores c;
    for (; c.n < 64; ++c.n) {
        c.cap[c.n] = ReadCpu(c.n, "cpu_capacity");
        c.freq[c.n] = ReadCpu(c.n, "cpufreq/cpuinfo_max_freq");
        if (!c.cap[c.n] && !c.freq[c.n]) break;
    }
    for (int i = 0, first = 0; i < c.n; ++i) {
        if (!c.cap[i]) continue;
        if (!first) first = c.cap[i];
        if (c.cap[i] != first) c.from_freq = false;
    }
    return c;
}

// Reads this device's cores; *total = how many there are.
inline uint64_t DeviceCoreMask(int percent, int* total) {
    const Cores c = ReadCores();
    *total = c.n;
    return CoreMask(c.rank(), c.n, percent, c.from_freq);
}

}  // namespace native
