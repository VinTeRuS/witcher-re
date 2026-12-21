// Host-side checks of the pointer-only CRT semantics in src/native/crt80_pure.h. Run from the repo root:
//   g++ -std=c++17 -Wall -Wextra -Isrc/native tests/crt80_test.cpp -o /tmp/crt80_test && /tmp/crt80_test
#undef NDEBUG
#include <fcntl.h>

#include <cassert>
#include <cstdlib>
#include <cstdio>
#include <cstring>

#include "crt80_pure.h"
#include "crt_text.h"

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
    // strcpy_s / strcat_s / strncpy_s: a full destination, size 0, and no room.
    char b[4] = "xy";
    assert(StrcpyS(b, sizeof b, "abc") == 0 && !strcmp(b, "abc"));
    assert(StrcpyS(b, sizeof b, "abcd") == kERANGE && !b[0]);
    assert(StrcpyS(b, 0, "a") == kEINVAL && StrcatS(b, 0, "a") == kEINVAL);
    memcpy(b, "full", 4);
    assert(StrcatS(b, sizeof b, "a") == kEINVAL && !b[0]);
    assert(StrcatS(b, sizeof b, "ab") == 0 && StrcatS(b, sizeof b, "cd") == kERANGE && !b[0]);
    assert(StrncpyS(b, sizeof b, "abcdef", 2) == 0 && !strcmp(b, "ab"));
    assert(StrncpyS(b, sizeof b, "abcdef", kTruncate) == kSTRUNCATE && !strcmp(b, "abc"));
    assert(StrncpyS(b, sizeof b, "abcdef", 4) == kERANGE && !b[0]);
    char16_t wb[3] = u"a";
    assert(StrcatS<char16_t>(wb, 3, u"bc") == kERANGE && !wb[0]);

    char m[4] = "abc";
    assert(MemcpyS(m, 4, "12345", 5, false) == kERANGE && !strcmp(m, "abc"));
    assert(MemcpyS(m, 4, "12345", 5, true) == kERANGE && !m[0] && !m[3]);

    char it[8];
    assert(ItoaS(-2147483647 - 1, it, sizeof it, 10) == kERANGE && !it[0]);
    assert(ItoaS(-12, it, sizeof it, 10) == 0 && !strcmp(it, "-12"));
    assert(ItoaS(255, it, 3, 16) == 0 && !strcmp(it, "ff"));
    assert(ItoaS(255, it, 2, 16) == kERANGE && ItoaS(1, it, 0, 10) == kEINVAL && ItoaS(1, it, 8, 37) == kEINVAL);

    char p4[4];
    assert(PrintS(p4, 4, kNoLimit, "abc") == 3 && PrintS(p4, 4, kNoLimit, "abcd") == -1 && !p4[0]);
    assert(PrintS(p4, 4, kTruncate, "abcdef") == -1 && !strcmp(p4, "abc"));
    assert(PrintS(p4, 4, 2, "abcdef") == -1 && !strcmp(p4, "ab"));

    // Text mode: CRLF <-> LF, Ctrl-Z, positions in file bytes, pairs across the read buffer.
    char path[] = "/tmp/crt80_text_XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    TextStream t(fd);
    assert(t.Write("one\ntwo\n", 8) == 8 && lseek(fd, 0, SEEK_END) == 10);
    assert(t.Seek(0, SEEK_SET) == 0);
    char in[16] = {};
    assert(t.Read(in, 4) == 4 && !memcmp(in, "one\n", 4) && t.Seek(0, SEEK_CUR) == 5);
    off_t mark = t.Seek(0, SEEK_CUR);
    assert(t.Read(in, 16) == 4 && !memcmp(in, "two\n", 4) && t.Seek(0, SEEK_CUR) == 10);
    assert(t.Seek(mark, SEEK_SET) == mark && t.Read(in, 1) == 1 && in[0] == 't');
    assert(t.Write("W", 1) == 1 && t.Seek(5, SEEK_SET) == 5 && t.Read(in, 3) == 3 && !memcmp(in, "tWo", 3));
    assert(ftruncate(fd, 0) == 0 && pwrite(fd, "a\rb\r\n\x1azz", 8, 0) == 8 && t.Seek(0, SEEK_SET) == 0);
    assert(t.Read(in, 16) == 4 && !memcmp(in, "a\rb\n", 4) && t.Read(in, 16) == 0);
    std::string big(sizeof t.raw - 1, 'x');
    big += "\r\ny\r";
    assert(ftruncate(fd, 0) == 0 && pwrite(fd, big.data(), big.size(), 0) == ssize_t(big.size()) && t.Seek(0, SEEK_SET) == 0);
    std::string text(big.size(), 0);
    long n = t.Read(&text[0], text.size());
    assert(n == long(big.size()) - 1 && text[sizeof t.raw - 1] == '\n' && text[n - 1] == '\r');
    close(fd);
    unlink(path);
    puts("crt80: ok");
}
