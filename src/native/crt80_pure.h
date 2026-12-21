// MSVCR80 semantics that need only host pointers, shared by crt80.cpp and tests/crt80_test.cpp. C is char or
// char16_t (guest wchar_t).
#pragma once

#include <cstddef>
#include <cstdint>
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

// In-place heapsort: the comparator only ever sees elements of the array itself (glibc's qsort may hand it copies in
// host memory, which the guest cannot address). cmp(a, b) takes element pointers.
template <typename Cmp>
void Sort(uint8_t* base, size_t n, size_t width, Cmp cmp) {
    auto at = [&](size_t i) { return base + i * width; };
    auto swap = [&](size_t a, size_t b) {
        for (size_t k = 0; k < width; ++k) {
            uint8_t t = at(a)[k];
            at(a)[k] = at(b)[k];
            at(b)[k] = t;
        }
    };
    auto sift = [&](size_t i, size_t end) {
        for (size_t c; (c = 2 * i + 1) < end; i = c) {
            if (c + 1 < end && cmp(at(c), at(c + 1)) < 0) ++c;
            if (cmp(at(i), at(c)) >= 0) break;
            swap(i, c);
        }
    };
    for (size_t i = n / 2; i-- > 0;) sift(i, n);
    for (size_t end = n; end > 1;) {
        swap(0, --end);
        sift(0, end);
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
