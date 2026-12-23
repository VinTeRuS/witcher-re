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
    printf("cores: %d failed\n", failed);
    return failed != 0;
}
