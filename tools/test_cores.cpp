// Core masks and thread placement on fake core tables.
//   g++ -std=c++20 -Wall -I src/native tools/test_cores.cpp -o /tmp/t && /tmp/t
#include <cstdlib>
#include <initializer_list>

#include "cores.h"

using namespace native;
#define CHECK(x) if (!(x)) return fprintf(stderr, "line %d: %s\n", __LINE__, #x), 1

int main() {
    struct Soc { int cap[8]; uint64_t main, fast; bool light; };
    const Soc socs[] = {
        {{380, 380, 380, 380, 380, 380, 1024, 1024}, 0xc0, 0xc0, false},  // 2+6: Dimensity 7050
        {{160, 160, 160, 160, 498, 498, 1024, 1024}, 0xc0, 0xf0, true},   // 4+2+2: Tensor G1, main only on X1
        {{250, 250, 250, 250, 1024, 1024, 1024, 1024}, 0xf0, 0xf0, true},  // 4+4
        {{300, 300, 300, 300, 780, 780, 1024, 1024}, 0xf0, 0xf0, true},    // 2+2+4
        {{300, 300, 300, 300, 780, 780, 780, 1024}, 0xf0, 0xf0, true},     // 1+3+4
    };
    for (const Soc& s : socs) {
        const uint64_t main = CoreMask(s.cap, 8, 50, false), fast = CoreMask(s.cap, 8, 0, false);
        CHECK(main == s.main);
        CHECK(fast == s.fast);
        CHECK(PinLightThreads(fast) == s.light);
    }
    // the same 2+6 known only by frequency (capacities missing)
    const int freq[8] = {2000000, 2000000, 2000000, 2000000, 2000000, 2000000, 2600000, 2600000};
    CHECK(CoreMask(freq, 8, 0, true) == 0xc0);
    puts("cores: ok");
}
