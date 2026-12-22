// MSVCR80 semantics that need only host pointers, shared by crt80.cpp and tests/crt80_test.cpp. C is char or
// char16_t (guest wchar_t).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace native::crt {

constexpr int kEINVAL = 22, kERANGE = 34, kEILSEQ = 42, kSTRUNCATE = 80;
constexpr uint32_t kTruncate = 0xffffffffu;  // _TRUNCATE

template <typename C>
size_t Len(const C* s) {
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}

template <typename C>
int StrncatS(C* dst, size_t size, const C* src, uint32_t count) {
    if (!dst || !size) return kEINVAL;
    size_t have = 0;
    while (have < size && dst[have]) ++have;
    if (have == size || (!src && count)) {
        dst[0] = 0;
        return kEINVAL;
    }
    size_t n = 0;
    while (n < count && src && src[n]) ++n;
    int r = 0;
    if (n >= size - have) {
        if (count != kTruncate) {
            dst[0] = 0;
            return kERANGE;
        }
        n = size - have - 1;
        r = kSTRUNCATE;
    }
    for (size_t i = 0; i < n; ++i) dst[have + i] = src[i];
    dst[have + n] = 0;
    return r;
}

// strncpy_s; strcpy_s is kNoLimit.
constexpr uint32_t kNoLimit = 0xfffffffeu;
template <typename C>
int StrncpyS(C* dst, size_t size, const C* src, uint32_t count) {
    if (!dst && !size && !count) return 0;
    if (!dst || !size) return kEINVAL;
    if (!src) {
        dst[0] = 0;
        return count ? kEINVAL : 0;
    }
    dst[0] = 0;
    return StrncatS(dst, size, src, count);
}
template <typename C>
int StrcpyS(C* dst, size_t size, const C* src) {
    return StrncpyS(dst, size, src, kNoLimit);
}
template <typename C>
int StrcatS(C* dst, size_t size, const C* src) {
    return StrncatS(dst, size, src, kNoLimit);
}

// memcpy_s / memmove_s: nothing is copied when it does not fit; memcpy_s also clears the destination.
inline int MemcpyS(void* dst, size_t size, const void* src, size_t count, bool clear) {
    if (!count) return 0;
    if (!dst) return kEINVAL;
    if (!src || count > size) {
        if (clear) memset(dst, 0, size);
        return !src ? kEINVAL : kERANGE;
    }
    memmove(dst, src, count);
    return 0;
}

// _itoa_s: the sign only in radix 10.
inline int ItoaS(int32_t value, char* dst, size_t size, unsigned radix) {
    if (!dst || !size) return kEINVAL;
    dst[0] = 0;
    if (radix < 2 || radix > 36) return kEINVAL;
    bool negative = radix == 10 && value < 0;
    uint32_t v = negative ? 0u - uint32_t(value) : uint32_t(value);
    char r[40];
    size_t n = 0;
    do {
        r[n++] = "0123456789abcdefghijklmnopqrstuvwxyz"[v % radix];
        v /= radix;
    } while (v);
    if (negative) r[n++] = '-';
    if (n >= size) return kERANGE;
    for (size_t i = 0; i < n; ++i) dst[i] = r[n - 1 - i];
    dst[n] = 0;
    return 0;
}

// Stores a formatted string `s` as sprintf_s / _snprintf_s(count) do: the length, or -1 when it was cut or refused.
inline int PrintS(char* dst, size_t size, uint32_t count, const std::string& s) {
    if (!dst || !size) return -1;
    size_t n = s.size() < count ? s.size() : count;
    bool cut = n < s.size();
    if (n >= size) {
        cut = true;
        n = count == kTruncate ? size - 1 : 0;
    }
    memcpy(dst, s.data(), n);
    dst[n] = 0;
    return cut ? -1 : int(n);
}

// Returns the token or null; *ctx is where the next call resumes.
inline char* StrtokS(char* s, const char* delim, char** ctx) {
    if (!s) s = *ctx;
    if (!s) return nullptr;
    auto is_delim = [delim](char ch) {
        for (const char* d = delim; *d; ++d)
            if (*d == ch) return true;
        return false;
    };
    while (*s && is_delim(*s)) ++s;
    if (!*s) {
        *ctx = s;
        return nullptr;
    }
    char* e = s;
    while (*e && !is_delim(*e)) ++e;
    if (*e) *e++ = 0;
    *ctx = e;
    return s;
}

// _splitpath_s: a null buffer (size 0) skips the part; a part that does not fit empties all of them (ERANGE).
template <typename C>
int SplitPath(const C* path, C* const out[4], const size_t size[4]) {
    if (!path) return kEINVAL;
    for (int i = 0; i < 4; ++i)
        if (!out[i] != !size[i]) return kEINVAL;
    size_t n = Len(path), drive = n >= 2 && path[1] == ':' ? 2 : 0, name = drive, ext = n;
    for (size_t i = drive; i < n; ++i)
        if (path[i] == '\\' || path[i] == '/') name = i + 1;
    for (size_t i = name; i < n; ++i)
        if (path[i] == '.') ext = i;
    const size_t start[4] = {0, drive, name, ext}, end[4] = {drive, name, ext, n};
    for (int i = 0; i < 4; ++i) {
        if (out[i] && end[i] - start[i] >= size[i]) {
            for (int k = 0; k < 4; ++k)
                if (out[k]) out[k][0] = 0;
            return kERANGE;
        }
    }
    for (int i = 0; i < 4; ++i) {
        if (!out[i]) continue;
        size_t len = end[i] - start[i];
        for (size_t k = 0; k < len; ++k) out[i][k] = path[start[i] + k];
        out[i][len] = 0;
    }
    return 0;
}

// _makepath without its _MAX_PATH limit (the caller truncates).
template <typename C>
std::basic_string<C> MakePath(const C* drive, const C* dir, const C* fname, const C* ext) {
    std::basic_string<C> r;
    if (drive && *drive) {
        r += *drive;
        r += C(':');
    }
    if (dir && *dir) {
        r += dir;
        if (r.back() != C('\\') && r.back() != C('/')) r += C('\\');
    }
    if (fname) r += fname;
    if (ext && *ext) {
        if (*ext != C('.')) r += C('.');
        r += ext;
    }
    return r;
}

// The quicksort of msvcr80's qsort/qsort_s (same compares, same swaps, so equal keys end up in the game's original
// order; glibc's qsort may also hand the comparator copies in host memory, which the guest cannot address).
// cmp(a, b) takes element pointers. Checked against the DLL by tests/native/qsort_diff.cpp.
template <typename Cmp>
void Sort(uint8_t* base, size_t n, size_t width, Cmp cmp) {
    if (n < 2) return;
    auto swap = [width](uint8_t* a, uint8_t* b) {
        if (a == b) return;
        for (size_t k = 0; k < width; ++k) {
            uint8_t t = a[k];
            a[k] = b[k];
            b[k] = t;
        }
    };
    uint8_t *lostk[64], *histk[64];
    int depth = 0;
    uint8_t *lo = base, *hi = base + width * (n - 1);
    for (;;) {
        const size_t size = size_t(hi - lo) / width + 1;
        if (size <= 8) {  // selection sort
            for (uint8_t* end = hi; end > lo; end -= width) {
                uint8_t* max = lo;
                for (uint8_t* p = lo + width; p <= end; p += width)
                    if (cmp(p, max) > 0) max = p;
                swap(max, end);
            }
        } else {
            uint8_t* mid = lo + size / 2 * width;
            if (cmp(lo, mid) > 0) swap(lo, mid);
            if (cmp(lo, hi) > 0) swap(lo, hi);
            if (cmp(mid, hi) > 0) swap(mid, hi);
            uint8_t *up = lo, *down = hi;
            for (;;) {
                if (mid > up) do up += width; while (up < mid && cmp(up, mid) <= 0);
                if (mid <= up) do up += width; while (up <= hi && cmp(up, mid) <= 0);
                do down -= width; while (down > mid && cmp(down, mid) > 0);
                if (down < up) break;
                swap(up, down);
                if (mid == down) mid = up;  // the pivot element moved
            }
            down += width;
            if (mid < down) do down -= width; while (down > mid && cmp(down, mid) == 0);
            if (mid >= down) do down -= width; while (down > lo && cmp(down, mid) == 0);
            // the smaller part next, the larger one stacked
            if (down - lo >= hi - up) {
                if (lo < down) lostk[depth] = lo, histk[depth] = down, ++depth;
                if (up < hi) { lo = up; continue; }
            } else {
                if (up < hi) lostk[depth] = up, histk[depth] = hi, ++depth;
                if (lo < down) { hi = down; continue; }
            }
        }
        if (!depth) return;
        --depth;
        lo = lostk[depth], hi = histk[depth];
    }
}

// cmp(element) compares the key with that element.
template <typename Cmp>
const uint8_t* Search(const uint8_t* base, size_t n, size_t width, Cmp cmp) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int r = cmp(base + mid * width);
        if (!r) return base + mid * width;
        if (r < 0) hi = mid;
        else lo = mid + 1;
    }
    return nullptr;
}

}  // namespace native::crt
