// Host-side checks of the pointer-only CRT semantics in src/native/crt80_pure.h. Run from the repo root:
//   g++ -std=c++17 -Wall -Wextra -Isrc/native tests/crt80_test.cpp -o /tmp/crt80_test && /tmp/crt80_test
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <cstring>

#include "crt80_pure.h"

using namespace native::crt;

int main() {
    char d[8] = "abc";
    assert(StrncatS(d, sizeof d, "def", 2) == 0 && !strcmp(d, "abcde"));
    assert(StrncatS(d, sizeof d, "xyzw", kTruncate) == kSTRUNCATE && !strcmp(d, "abcdexy"));
    assert(StrncatS(d, sizeof d, "q", 1) == kERANGE && !d[0]);
    char full[2] = {'a', 'b'};
    assert(StrncatS(full, 2, "c", 1) == kEINVAL && !full[0]);

    char s[] = ",,a,;b,", *ctx = nullptr;
    assert(!strcmp(StrtokS(s, ",;", &ctx), "a"));
    assert(!strcmp(StrtokS(nullptr, ",;", &ctx), "b"));
    assert(!StrtokS(nullptr, ",;", &ctx) && !StrtokS(nullptr, ",;", &ctx));

    char drive[3], dir[16], name[16], ext[8];
    char* out[4] = {drive, dir, name, ext};
    size_t size[4] = {3, 16, 16, 8};
    assert(SplitPath("C:\\a.b/c\\file.tar.gz", out, size) == 0);
    assert(!strcmp(drive, "C:") && !strcmp(dir, "\\a.b/c\\") && !strcmp(name, "file.tar") && !strcmp(ext, ".gz"));
    assert(SplitPath("noext", out, size) == 0 && !drive[0] && !dir[0] && !strcmp(name, "noext") && !ext[0]);
    size[2] = 3;
    assert(SplitPath("C:\\long.x", out, size) == kERANGE && !drive[0] && !ext[0]);
    char* none[4] = {};
    size_t zero[4] = {};
    assert(SplitPath("a", none, zero) == 0);

    assert(MakePath<char16_t>(u"c", u"\\x", u"f", u"txt") == u"c:\\x\\f.txt");
    assert(MakePath<char16_t>(u"D:", u"x/", u"f", u".e") == u"D:x/f.e");
    assert(MakePath<char16_t>(nullptr, nullptr, u"f", nullptr) == u"f");

    // qsort_s / bsearch: elements wider than the key, duplicates, every size up to 200.
    for (int n = 0; n <= 200; ++n) {
        struct E {
            int key, tag;
        } a[201];
        for (int i = 0; i < n; ++i) a[i] = {(i * 37 + 11) % 23, ((i * 37 + 11) % 23) * 10};
        uint8_t* base = reinterpret_cast<uint8_t*>(a);
        Sort(base, size_t(n), sizeof(E), [&](const uint8_t* x, const uint8_t* y) {
            assert(x >= base && x < base + n * sizeof(E) && y >= base && y < base + n * sizeof(E));
            return reinterpret_cast<const E*>(x)->key - reinterpret_cast<const E*>(y)->key;
        });
        for (int i = 1; i < n; ++i) assert(a[i - 1].key <= a[i].key);
        for (int i = 0; i < n; ++i) assert(a[i].tag == a[i].key * 10);
        for (int key = -1; key <= 23; ++key) {
            bool present = false;
            for (int i = 0; i < n; ++i) present |= a[i].key == key;
            const uint8_t* hit = Search(base, size_t(n), sizeof(E), [&](const uint8_t* e) {
                return key - reinterpret_cast<const E*>(e)->key;
            });
            assert(present ? hit && reinterpret_cast<const E*>(hit)->key == key : !hit);
        }
    }
    puts("crt80: ok");
}
