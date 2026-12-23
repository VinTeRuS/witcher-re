// g++ -std=c++17 -I src/native tests/cores_test.cpp -o build/cores_test && build/cores_test
// Capacities: dmips x max clock from the mainline Linux qcom device trees; rows marked ~ are estimates.
#include <cstdio>
#include <vector>

#include "cores.h"

struct Row {
    const char* soc;
    std::vector<int> rank;
    bool freq;
    uint64_t main, helper;  // 0 = not pinned
};

int main() {
    const Row rows[] = {
        {"SD660", {532, 532, 532, 532, 1024, 1024, 1024, 1024}, false, 0xf0, 0xf0},
        {"SD665", {573, 573, 573, 573, 1024, 1024, 1024, 1024}, false, 0xf0, 0xf0},
        {"SD695 ~", {390, 390, 390, 390, 390, 390, 1024, 1024}, false, 0xc0, 0xc0},
        {"SD730/750G ~", {324, 324, 324, 324, 324, 324, 1024, 1024}, false, 0xc0, 0xc0},
        {"SD778G ~", {380, 380, 380, 380, 900, 900, 900, 1024}, false, 0xf0, 0xf0},
        {"SD845 ~", {400, 400, 400, 400, 1024, 1024, 1024, 1024}, false, 0xf0, 0xf0},
        {"SD855", {307, 307, 307, 307, 871, 871, 871, 1024}, false, 0xf0, 0xf0},
        {"SD865", {284, 284, 284, 284, 871, 871, 871, 1024}, false, 0xf0, 0xf0},
        {"SD888", {325, 325, 325, 325, 828, 828, 828, 1024}, false, 0xf0, 0xf0},
        {"8 Gen 1 ~", {380, 380, 380, 380, 830, 830, 830, 1024}, false, 0xf0, 0xf0},
        {"8 Gen 2", {204, 204, 204, 609, 609, 609, 609, 1024}, false, 0xf8, 0xf8},
        {"8 Gen 3", {196, 196, 721, 721, 721, 650, 650, 1024}, false, 0xfc, 0xfc},
        {"7+ Gen 2 ~", {300, 300, 300, 300, 800, 800, 800, 1024}, false, 0xf0, 0xf0},
        {"8 Elite ~", {837, 837, 837, 837, 837, 837, 1024, 1024}, false, 0, 0},
        {"Tensor G1", {160, 160, 160, 160, 498, 498, 1024, 1024}, false, 0xc0, 0xf0},
        {"855 by clock", {1785600, 1785600, 1785600, 1785600, 2419200, 2419200, 2419200, 2841600}, true, 0xf0, 0xf0},
        {"665 by clock", {1804800, 1804800, 1804800, 1804800, 2016000, 2016000, 2016000, 2016000}, true, 0xf0, 0xf0},
        {"one core offline", {0, 307, 307, 307, 871, 871, 871, 1024}, false, 0xf0, 0xf0},
        {"all equal", {1024, 1024, 1024, 1024}, false, 0, 0},
        {"unknown", {0, 0, 0, 0}, true, 0, 0},
    };
    int failed = 0;
    for (const Row& r : rows) {
        const int n = int(r.rank.size());
        const uint64_t m = native::CoreMask(r.rank.data(), n, 50, r.freq);
        const uint64_t h = native::CoreMask(r.rank.data(), n, 0, r.freq);
        if (m != r.main || h != r.helper) {
            printf("FAIL %s: main %llx helper %llx\n", r.soc, (unsigned long long)m, (unsigned long long)h);
            ++failed;
        }
    }
    // MainCores: the main thread under thermal limits. Clocks in kHz, allowed per cluster.
    struct Heat {
        const char* what;
        std::vector<int> cap, max, allowed;
        uint64_t now, want;  // now 0 = still on its base cores
    };
    const std::vector<int> g1 = {160, 160, 160, 160, 498, 498, 1024, 1024};
    const std::vector<int> g1_max = {1803000, 1803000, 1803000, 1803000, 2253000, 2253000, 2802000, 2802000};
    auto g1_at = [&](int x1) { std::vector<int> a = g1_max; a[6] = a[7] = x1; return a; };
    const std::vector<int> sd855 = {307, 307, 307, 307, 871, 871, 871, 1024};
    const std::vector<int> sd855_max = {1785600, 1785600, 1785600, 1785600, 2419200, 2419200, 2419200, 2841600};
    auto at = [](std::vector<int> a, int core, int khz) { a[core] = khz; return a; };
    const std::vector<int> g3 = {196, 196, 721, 721, 721, 650, 650, 1024};
    const std::vector<int> g3_max = {2265600, 2265600, 3148800, 3148800, 3148800, 2956800, 2956800, 3302400};
    const Heat heat[] = {
        {"G1 cool", g1, g1_max, g1_max, 0, 0xc0},
        {"G1 at 1.426 (X1 still faster)", g1, g1_max, g1_at(1426000), 0, 0xc0},
        {"G1 at 0.98", g1, g1_max, g1_at(980000), 0, 0x30},
        {"G1 0.98 -> 1.426: stays moved", g1, g1_max, g1_at(1426000), 0x30, 0x30},
        {"G1 recovered", g1, g1_max, g1_at(1826000), 0x30, 0xc0},
        {"855 cool", sd855, sd855_max, sd855_max, 0, 0xf0},
        {"855 prime throttled", sd855, sd855_max, at(sd855_max, 7, 1900000), 0, 0x70},
        {"8 Gen 3 cool", g3, g3_max, g3_max, 0, 0xfc},
        {"8 Gen 3 prime throttled", g3, g3_max, at(g3_max, 7, 1900000), 0, 0x7c},
        {"by clock, prime throttled", {}, sd855_max, at(sd855_max, 7, 1900000), 0, 0x70},
        {"no allowed clocks", g1, g1_max, std::vector<int>(8, 0), 0, 0xc0},
        {"no data", {}, {}, {}, 0, 0},
    };
    for (const Heat& h : heat) {
        const bool from_freq = h.cap.empty();
        const std::vector<int>& rank = from_freq ? h.max : h.cap;
        const int n = int(rank.size());
        int64_t speed[64] = {};
        for (int i = 0; i < n; ++i) speed[i] = native::AllowedSpeed(h.allowed[i], from_freq ? 0 : h.cap[i], h.max[i], from_freq);
        const uint64_t base = native::CoreMask(rank.data(), n, 50, from_freq);
        const uint64_t fast = native::CoreMask(rank.data(), n, 0, from_freq);
        const uint64_t m = native::MainCores(rank.data(), speed, n, base, fast, h.now ? h.now : base);
        if (m != h.want) {
            printf("FAIL %s: %llx\n", h.what, (unsigned long long)m);
            ++failed;
        }
    }
    printf("cores: %d failed\n", failed);
    return failed != 0;
}
