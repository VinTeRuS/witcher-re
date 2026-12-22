// native::crt::Sort against the real msvcr80 qsort_s: same compare sequence and same result, with many equal keys.
//   i686-w64-mingw32-g++ -std=c++17 -O2 -static -Isrc/native tests/qsort_diff.cpp -o /tmp/qsort_diff.exe
//   wine qsort_diff.exe <path to the genuine msvcr80.dll>   (a throwaway WINEPREFIX will do)
#include <windows.h>
#include <cstdio>
#include <random>
#include <vector>
#include "crt80_pure.h"

struct E { uint32_t key, id; };
static std::vector<uint32_t> trace;
static const E* first;
static int Compare(const void* a, const void* b) {
    const E *x = static_cast<const E*>(a), *y = static_cast<const E*>(b);
    trace.push_back(uint32_t(x - first) << 16 | uint32_t(y - first));
    return x->key < y->key ? -1 : x->key > y->key;
}
static int __cdecl CompareS(void*, const void* a, const void* b) { return Compare(a, b); }

int main(int argc, char** argv) {
    using QsortS = void(__cdecl*)(void*, size_t, size_t, int(__cdecl*)(void*, const void*, const void*), void*);
    HMODULE dll = LoadLibraryA(argc > 1 ? argv[1] : "msvcr80.dll");
    auto real = dll ? reinterpret_cast<QsortS>(reinterpret_cast<void*>(GetProcAddress(dll, "qsort_s"))) : nullptr;
    if (!real) return puts("no msvcr80 qsort_s"), 2;
    std::mt19937 rng(1);
    for (int run = 0; run < 20000; ++run) {
        std::vector<E> a(rng() % (run % 100 ? 80 : 3000));
        const uint32_t keys = 1 + rng() % (2 * a.size() + 1);
        const int shape = run % 4;  // random, sorted, reversed, all equal
        for (uint32_t i = 0; i < a.size(); ++i)
            a[i] = {shape == 1 ? i / 3 : shape == 2 ? uint32_t(a.size()) - i : shape == 3 ? 0 : uint32_t(rng() % keys), i};
        std::vector<E> b = a;
        trace.clear(), first = a.data();
        real(a.data(), a.size(), sizeof(E), CompareS, nullptr);
        const std::vector<uint32_t> want = trace;
        trace.clear(), first = b.data();
        native::crt::Sort(reinterpret_cast<uint8_t*>(b.data()), b.size(), sizeof(E),
                          [](const uint8_t* x, const uint8_t* y) { return Compare(x, y); });
        if (trace != want || (!a.empty() && memcmp(a.data(), b.data(), a.size() * sizeof(E))))
            return printf("differs: run %d, %u elements\n", run, unsigned(a.size())), 1;
    }
    puts("qsort: 20000 arrays identical to msvcr80");
    return 0;
}
