// MSVCR80 functions that witcher.exe and its recompiled DLLs import and msvcrt.cpp does not provide. The C locale and
// a single-byte code page throughout.
#include <dirent.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <map>
#include <mutex>
#include <vector>

#include "crt.h"
#include "crt80_pure.h"
#include "crt_text.h"

namespace native {
namespace {

#define C(name) void m_##name(Ctx* c)
constexpr uint32_t kFail = 0xffffffffu;

inline char16_t* W(uint32_t a) { return Ptr<char16_t>(a); }
uint32_t WLen(uint32_t s) { return uint32_t(crt::Len(W(s))); }
void Return64(Ctx* c, uint64_t v) {
    c->edx = uint32_t(v >> 32);
    Return(c, uint32_t(v));
}
// 0 on success, else errno.
void ReturnErrno(Ctx* c, int e) {
    if (e) Errno() = e;
    Return(c, uint32_t(e));
}
// POSIX-style result: -1 and errno on failure.
void ReturnResult(Ctx* c, long r) {
    if (r < 0) Errno() = errno;
    Return(c, uint32_t(r));
}

// ---------------- data imports ----------------
uint32_t Block(uint32_t size) {
    uint32_t p = HeapAlloc(size);
    memset(Ptr<void>(p), 0, size);
    return p;
}
uint32_t Int(uint32_t v) {
    uint32_t p = Block(4);
    W32(p, v);
    return p;
}
#define DATA(fn, expr)                \
    uint32_t fn() {                   \
        static const uint32_t v = expr; \
        return v;                     \
    }
DATA(d_acmdln, Int(GuestStrdup("\"C:\\Game\\System\\witcher.exe\"")))
DATA(d_adjust_fdiv, Int(0))
DATA(d_argc, Int(1))
uint32_t NewArgv() {
    uint32_t argv = Block(8);
    W32(argv, GuestStrdup("C:\\Game\\System\\witcher.exe"));
    return Int(argv);
}
DATA(d_argv, NewArgv())
DATA(d_mb_cur_max, Int(1))

// ctype table of the C locale, indexed -128..255 (callers index it with signed chars).
uint32_t NewCtype() {
    uint32_t t = Block(384 * 2) + 256;
    for (int ch = 0; ch < 128; ++ch) {
        uint16_t m = 0;
        if (isupper(ch)) m |= 0x101;
        if (islower(ch)) m |= 0x102;
        if (isdigit(ch)) m |= 0x4;
        if (isspace(ch)) m |= 0x8;
        if (ispunct(ch)) m |= 0x10;
        if (iscntrl(ch)) m |= 0x20;
        if (ch == ' ') m |= 0x40;
        if (isxdigit(ch)) m |= 0x80;
        W16(t + 2 * uint32_t(ch), m);
    }
    return t;
}
DATA(CtypeTable, NewCtype())
DATA(d_pctype, Int(CtypeTable()))

// ioinfo (36 bytes, osfile flags at +4), as inlined fd checks read it: __pioinfo[fd >> 5][fd & 31].
uint32_t NewPioinfo() {
    uint32_t chunk = Block(32 * 36), table = Block(64 * 4);
    for (uint32_t fd = 0; fd < 3; ++fd) W8(chunk + 36 * fd + 4, 0x01);  // FOPEN
    for (uint32_t i = 0; i < 64; ++i) W32(table + 4 * i, chunk);
    return table;
}
DATA(d_pioinfo, NewPioinfo())
DATA(d_badioinfo, Block(36))
#undef DATA

// ---------------- C++ runtime objects ----------------
// std::exception is {vtable, const char* what, int doFree}; vtable = {scalar deleting destructor, what}, with the
// RTTI complete object locator in front.
uint32_t TypeDesc(const char* name) {
    uint32_t td = Block(8 + uint32_t(strlen(name)) + 1);
    strcpy(Str(td + 8), name);
    return td;
}
uint32_t BaseDesc(uint32_t td, uint32_t contained) {
    uint32_t b = Block(24);
    W32(b, td);
    W32(b + 4, contained);
    W32(b + 12, kFail);  // pdisp -1
    return b;
}
uint32_t NewVtable(uint32_t bases, uint32_t nbases) {
    uint32_t chd = Block(16), col = Block(20), vt = Block(12);
    W32(chd + 8, nbases);
    W32(chd + 12, bases);
    W32(col + 12, R32(R32(bases)));
    W32(col + 16, chd);
    W32(vt, col);
    W32(vt + 4, ImportThunk("msvcr90.dll", "exception::scalar_deleting_dtor"));
    W32(vt + 8, ImportThunk("msvcr90.dll", "?what@exception@std@@UBEPBDXZ"));
    return vt + 4;
}
struct Vtables {
    uint32_t exception, bad_cast;
};
const Vtables& ExceptionVtables() {
    static const Vtables v = [] {
        uint32_t ex = BaseDesc(TypeDesc(".?AVexception@std@@"), 0);
        uint32_t ex_bases = Int(ex);
        uint32_t bc_bases = Block(8);
        W32(bc_bases, BaseDesc(TypeDesc(".?AVbad_cast@std@@"), 1));
        W32(bc_bases + 4, ex);
        return Vtables{NewVtable(ex_bases, 1), NewVtable(bc_bases, 2)};
    }();
    return v;
}
void InitException(uint32_t self, uint32_t vtable, uint32_t what, uint32_t owns) {
    W32(self, vtable);
    W32(self + 4, owns && what ? GuestStrdup(Str(what)) : what);
    W32(self + 8, owns && what ? 1 : 0);
}
void DestroyException(uint32_t self) {
    W32(self, ExceptionVtables().exception);
    if (R32(self + 8)) HeapFree(R32(self + 4));
}
// thiscall: this in ecx, the callee pops; constructors return this.
C(exception_ctor) {
    InitException(c->ecx, ExceptionVtables().exception, 0, 0);
    Return(c, c->ecx);
}
C(exception_ctor_str) {
    InitException(c->ecx, ExceptionVtables().exception, R32(Arg(c, 0)), 1);
    Return(c, c->ecx, 1);
}
C(exception_ctor_static) {
    InitException(c->ecx, ExceptionVtables().exception, R32(Arg(c, 0)), 0);
    Return(c, c->ecx, 2);
}
void CopyException(Ctx* c, uint32_t vtable) {
    uint32_t from = Arg(c, 0);
    InitException(c->ecx, vtable, R32(from + 4), R32(from + 8));
    Return(c, c->ecx, 1);
}
C(exception_copy) { CopyException(c, ExceptionVtables().exception); }
C(exception_dtor) {
    DestroyException(c->ecx);
    Return(c, 0);
}
C(exception_what) {
    static const uint32_t unknown = GuestStrdup("Unknown exception");
    uint32_t w = R32(c->ecx + 4);
    Return(c, w ? w : unknown);
}
C(exception_delete) {
    uint32_t self = c->ecx;
    DestroyException(self);
    if (Arg(c, 0) & 1) HeapFree(self);
    Return(c, self, 1);
}
C(bad_cast_ctor) {
    InitException(c->ecx, ExceptionVtables().bad_cast, Arg(c, 0), 1);
    Return(c, c->ecx, 1);
}
C(bad_cast_copy) { CopyException(c, ExceptionVtables().bad_cast); }
C(type_info_destroy) { Return(c, 0); }
C(_wassert) {
    Fatal("assertion failed: %s (%s:%u)", WideToUtf8(Arg(c, 0)).c_str(), WideToUtf8(Arg(c, 1)).c_str(), Arg(c, 2));
}
C(_invalid_parameter_noinfo) { Fatal("_invalid_parameter_noinfo from %08x", R32(c->esp)); }

// ---------------- memory ----------------
C(op_new_array) { Return(c, HeapAlloc(Arg(c, 0))); }
C(op_delete_array) {
    if (Arg(c, 0)) HeapFree(Arg(c, 0));
    Return(c, 0);
}
C(_calloc_crt) {
    uint64_t n = uint64_t(Arg(c, 0)) * Arg(c, 1);
    Return(c, n < 0x80000000u ? HeapAllocZeroed(uint32_t(n)) : 0);
}
C(_realloc_crt) { Return(c, HeapRealloc(Arg(c, 0), Arg(c, 1))); }
C(_msize) { Return(c, HeapSize(Arg(c, 0))); }
C(_get_heap_handle) { Return(c, 0x00ee0000u); }  // GetProcessHeap (kernel32.cpp)
// The handler and mode are remembered but never used: allocation failure just returns null.
uint32_t g_new_handler = 0, g_new_mode = 0;
C(_set_new_handler) {
    uint32_t old = g_new_handler;
    g_new_handler = Arg(c, 0);
    Return(c, old);
}
C(_set_new_mode) {
    uint32_t old = g_new_mode;
    g_new_mode = Arg(c, 0);
    Return(c, old);
}

// ---------------- strings ----------------
C(strlen) { Return(c, uint32_t(strlen(Str(Arg(c, 0))))); }
C(memcmp) { Return(c, uint32_t(memcmp(Ptr<void>(Arg(c, 0)), Ptr<void>(Arg(c, 1)), Arg(c, 2)))); }
C(_mbscmp) {
    int r = strcmp(Str(Arg(c, 0)), Str(Arg(c, 1)));
    Return(c, uint32_t(r < 0 ? -1 : r > 0));
}
C(_mbsnbcpy) { Return(c, Addr(strncpy(Str(Arg(c, 0)), Str(Arg(c, 1)), Arg(c, 2)))); }
C(strncat_s) { ReturnErrno(c, crt::StrncatS(Str(Arg(c, 0)), Arg(c, 1), Str(Arg(c, 2)), Arg(c, 3))); }
C(strtok_s) {
    uint32_t ctxp = Arg(c, 2);
    char* ctx = Str(R32(ctxp));
    char* tok = crt::StrtokS(Str(Arg(c, 0)), Str(Arg(c, 1)), &ctx);
    W32(ctxp, Addr(ctx));
    Return(c, Addr(tok));
}
C(_isctype) {
    int ch = int(Arg(c, 0));
    Return(c, ch >= -1 && ch < 256 ? R16(CtypeTable() + 2 * uint32_t(ch)) & Arg(c, 1) : 0);
}
C(isleadbyte) { Return(c, 0); }
std::string ToBase(uint64_t v, unsigned radix, bool negative) {
    std::string r;
    do {
        r += "0123456789abcdefghijklmnopqrstuvwxyz"[v % radix];
        v /= radix;
    } while (v);
    if (negative) r += '-';
    return std::string(r.rbegin(), r.rend());
}
C(_itoa) {
    int32_t v = int32_t(Arg(c, 0));
    uint32_t radix = Arg(c, 2);
    if (radix < 2 || radix > 36) {
        Errno() = crt::kEINVAL;
        Return(c, 0);
        return;
    }
    bool neg = radix == 10 && v < 0;
    strcpy(Str(Arg(c, 1)), ToBase(neg ? uint64_t(-int64_t(v)) : uint64_t(uint32_t(v)), radix, neg).c_str());
    Return(c, Arg(c, 1));
}
C(_ui64toa_s) {  // (unsigned __int64 value, char* buf, size_t size, int radix)
    uint64_t v = R64(c->esp + 4);
    uint32_t buf = Arg(c, 2), size = Arg(c, 3), radix = Arg(c, 4);
    if (!buf || !size || radix < 2 || radix > 36) return ReturnErrno(c, crt::kEINVAL);
    std::string s = ToBase(v, radix, false);
    if (s.size() >= size) {
        W8(buf, 0);
        return ReturnErrno(c, crt::kERANGE);
    }
    strcpy(Str(buf), s.c_str());
    Return(c, 0);
}
C(_strtoi64) {
    char* end;
    long long v = strtoll(Str(Arg(c, 0)), &end, int(Arg(c, 2)));
    if (Arg(c, 1)) W32(Arg(c, 1), Addr(end));
    Return64(c, uint64_t(v));
}

// ---- multibyte <-> wide (C locale: bytes are zero-extended, units above 255 have no byte) ----
C(mbstowcs) {
    uint32_t dst = Arg(c, 0), src = Arg(c, 1), max = Arg(c, 2), n = 0;
    while (R8(src + n) && (!dst || n < max)) {
        if (dst) W16(dst + 2 * n, R8(src + n));
        ++n;
    }
    if (dst && n < max) W16(dst + 2 * n, 0);
    Return(c, n);
}
// mbstowcs_s / wcstombs_s (size_t* converted, dst, size, src, count): *converted includes the terminator.
void ConvertS(Ctx* c, bool to_wide) {
    uint32_t ret = Arg(c, 0), dst = Arg(c, 1), size = Arg(c, 2), src = Arg(c, 3), count = Arg(c, 4), n = 0;
    auto put = [&](uint32_t i, uint32_t v) {
        if (to_wide) W16(dst + 2 * i, uint16_t(v));
        else W8(dst + i, uint8_t(v));
    };
    if (ret) W32(ret, 0);
    if (!dst != !size || !src) return ReturnErrno(c, crt::kEINVAL);
    for (;; ++n) {
        uint32_t v = to_wide ? R8(src + n) : R16(src + 2 * n);
        if (!v || (dst && n >= count)) break;
        if (v > 255 && !to_wide) {
            if (dst) put(0, 0);
            return ReturnErrno(c, crt::kEILSEQ);
        }
        if (dst && n + 1 >= size) {
            if (count != crt::kTruncate) {
                put(0, 0);
                return ReturnErrno(c, crt::kERANGE);
            }
            put(n, 0);
            if (ret) W32(ret, n + 1);
            Return(c, crt::kSTRUNCATE);
            return;
        }
        if (dst) put(n, v);
    }
    if (dst) put(n, 0);
    if (ret) W32(ret, n + 1);
    Return(c, 0);
}
C(mbstowcs_s) { ConvertS(c, true); }
C(wcstombs_s) { ConvertS(c, false); }
C(wctomb) {
    uint32_t dst = Arg(c, 0), ch = Arg(c, 1) & 0xffff;
    if (!dst) return Return(c, 0);  // no shift states
    if (ch > 255) {
        Errno() = crt::kEILSEQ;
        return Return(c, kFail);
    }
    W8(dst, uint8_t(ch));
    Return(c, 1);
}

// ---------------- sorting ----------------
C(bsearch) {
    uint32_t key = Arg(c, 0), cmp = Arg(c, 4);
    Return(c, Addr(crt::Search(Ptr<uint8_t>(Arg(c, 1)), Arg(c, 2), Arg(c, 3), [&](const uint8_t* e) {
        return int32_t(GuestCall(cmp, {key, Addr(e)}));
    })));
}
// The draw batch comparator f_006fa920, the only one sorted with every frame: elements are uint16 indices into the
// 68-byte records at `context`, ordered by the int at +8, then the float at +0x34.
static int32_t BatchCompare(uint32_t context, const uint8_t* a, const uint8_t* b) {
    const uint32_t x = context + 68u * R16(Addr(a)), y = context + 68u * R16(Addr(b));
    if (const uint32_t d = R32(x + 8) - R32(y + 8)) return int32_t(d);
    const float fx = RF32(x + 0x34), fy = RF32(y + 0x34);
    return fy > fx ? -1 : fx > fy;
}
C(qsort_s) {
    uint32_t cmp = Arg(c, 3), context = Arg(c, 4);
    if (cmp == 0x006fa920) {
        crt::Sort(Ptr<uint8_t>(Arg(c, 0)), Arg(c, 1), Arg(c, 2),
                  [context](const uint8_t* a, const uint8_t* b) { return BatchCompare(context, a, b); });
        Return(c, 0);
        return;
    }
    RecompFn fn = RecompLookup(cmp);
    if (!fn) Fatal("qsort_s: %08x is not a recompiled function", cmp);
    // Thousands of compares a frame: the cdecl comparator runs on the caller's context, no GuestCall set-up for each.
    const uint32_t esp = c->esp;
    crt::Sort(Ptr<uint8_t>(Arg(c, 0)), Arg(c, 1), Arg(c, 2), [&](const uint8_t* a, const uint8_t* b) {
        Push32(c, Addr(b));
        Push32(c, Addr(a));
        Push32(c, context);
        Push32(c, 0xfffffff0u);  // return address; never jumped to
        fn(c);
        c->esp = esp;
        return int32_t(c->eax);
    });
    Return(c, 0);
}
C(ldiv) {  // ldiv_t {quot, rem} in edx:eax
    int32_t n = int32_t(Arg(c, 0)), d = int32_t(Arg(c, 1));
    if (!d || (n == INT32_MIN && d == -1)) Fatal("ldiv(%d, %d) from %08x", n, d, R32(c->esp));
    c->edx = uint32_t(n % d);
    Return(c, uint32_t(n / d));
}

// ---------------- math ----------------
void Unary(Ctx* c, double (*f)(double)) {
    c->st[c->st_top & 7] = f(c->st[c->st_top & 7]);
    c->ret_target = Pop32(c);
}
C(_CItan) { Unary(c, [](double x) { return std::tan(x); }); }
C(_CIatan) { Unary(c, [](double x) { return std::atan(x); }); }
C(_CIatan2) {  // atan2(st1, st0), one value popped
    double x = c->st[c->st_top & 7];
    c->st_top = (c->st_top + 1) & 7;
    c->st[c->st_top] = std::atan2(c->st[c->st_top], x);
    c->ret_target = Pop32(c);
}
C(_ftol) {  // pops st0, truncated, into edx:eax
    double v = c->st[c->st_top & 7];
    c->st_top = (c->st_top + 1) & 7;
    int64_t r = v >= -9.2e18 && v <= 9.2e18 ? int64_t(v) : INT64_MIN;
    Return64(c, uint64_t(r));
}
C(atan2) { ReturnF(c, std::atan2(ArgD(c, 0), ArgD(c, 2))); }
C(cos) { ReturnF(c, std::cos(ArgD(c, 0))); }
C(exp) { ReturnF(c, std::exp(ArgD(c, 0))); }
C(log) { ReturnF(c, std::log(ArgD(c, 0))); }
C(pow) { ReturnF(c, std::pow(ArgD(c, 0), ArgD(c, 2))); }
C(sin) { ReturnF(c, std::sin(ArgD(c, 0))); }
C(sqrt) { ReturnF(c, std::sqrt(ArgD(c, 0))); }
C(tan) { ReturnF(c, std::tan(ArgD(c, 0))); }

// ---------------- time ----------------
const auto g_start = std::chrono::steady_clock::now();
C(clock) {  // CLOCKS_PER_SEC 1000, since process start
    Return(c, uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_start).count()));
}
C(_difftime64) { ReturnF(c, double(int64_t(R64(c->esp + 4)) - int64_t(R64(c->esp + 12)))); }
C(_localtime32) {
    time_t t = time_t(int32_t(R32(Arg(c, 0))));
    struct tm tm;
    localtime_r(&t, &tm);
    Return(c, WriteTm(tm));
}
uint32_t AscTime(const struct tm& t) {
    static const char* kDay[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char* kMonth[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    static thread_local uint32_t buf = 0;
    if (t.tm_wday < 0 || t.tm_wday > 6 || t.tm_mon < 0 || t.tm_mon > 11) {
        Errno() = crt::kEINVAL;
        return 0;
    }
    if (!buf) buf = HeapAlloc(64);
    snprintf(Str(buf), 64, "%s %s %02d %02d:%02d:%02d %d\n", kDay[t.tm_wday], kMonth[t.tm_mon], t.tm_mday, t.tm_hour,
             t.tm_min, t.tm_sec, t.tm_year + 1900);
    return buf;
}
C(asctime) { Return(c, AscTime(ReadTm(Arg(c, 0)))); }
C(_ctime64) {
    time_t t = time_t(R64(Arg(c, 0)));
    struct tm tm;
    if (t < 0 || !localtime_r(&t, &tm)) return Return(c, 0);
    Return(c, AscTime(tm));
}
// _Getdays/_Getmonths: ":abbr:full:abbr:full..." in a block the caller frees.
C(_Getdays) {
    Return(c, GuestStrdup(":Sun:Sunday:Mon:Monday:Tue:Tuesday:Wed:Wednesday:Thu:Thursday:Fri:Friday:Sat:Saturday"));
}
C(_Getmonths) {
    Return(c, GuestStrdup(":Jan:January:Feb:February:Mar:March:Apr:April:May:May:Jun:June:Jul:July:Aug:August"
                          ":Sep:September:Oct:October:Nov:November:Dec:December"));
}
// The time names are only handed back to _Strftime, which uses the C locale's.
C(_Gettnames) { Return(c, Block(0xb8)); }
C(_Strftime) {  // (char* out, size_t max, const char* fmt, const tm*, void* lc_time)
    struct tm t = ReadTm(Arg(c, 3));
    char buf[1024];
    buf[0] = 0;
    size_t n = strftime(buf, sizeof buf < Arg(c, 1) ? sizeof buf : Arg(c, 1), Str(Arg(c, 2)), &t);
    if (Arg(c, 1)) memcpy(Str(Arg(c, 0)), buf, n + 1);
    Return(c, uint32_t(n));
}

// ---------------- locale internals (msvcp80) ----------------
C(___lc_handle_func) {  // LCID[6] of the categories, all 0 in the C locale
    static const uint32_t handles = Block(6 * 4);
    Return(c, handles);
}
C(___lc_codepage_func) { Return(c, 0); }
C(___lc_collate_cp_func) { Return(c, 0); }
C(___mb_cur_max_l_func) { Return(c, 1); }
C(__pctype_func) { Return(c, CtypeTable()); }
C(_create_locale) {
    static const uint32_t locale = Block(8);
    Return(c, locale);
}
C(_free_locale) { Return(c, 0); }
C(_get_osplatform) {
    if (!Arg(c, 0)) return ReturnErrno(c, crt::kEINVAL);
    W32(Arg(c, 0), 2);  // VER_PLATFORM_WIN32_NT
    Return(c, 0);
}
std::u32string Units(uint32_t s, int32_t n, bool wide) {
    std::u32string u;
    for (uint32_t i = 0; n < 0 || i < uint32_t(n); ++i) {
        uint32_t v = wide ? R16(s + 2 * i) : R8(s + i);
        if (n < 0 && !v) break;
        u += char32_t(v);
    }
    return u;
}
// (locale, lcid, flags, s1, n1, s2, n2, code_page) -> CSTR_LESS_THAN 1, EQUAL 2, GREATER_THAN 3
void CompareStringCommon(Ctx* c, bool wide) {
    std::u32string a = Units(Arg(c, 3), int32_t(Arg(c, 4)), wide), b = Units(Arg(c, 5), int32_t(Arg(c, 6)), wide);
    if (Arg(c, 2) & 1) {  // NORM_IGNORECASE
        for (auto& v : a) v = char32_t(towlower(wint_t(v)));
        for (auto& v : b) v = char32_t(towlower(wint_t(v)));
    }
    int r = a.compare(b);
    Return(c, r < 0 ? 1 : r > 0 ? 3 : 2);
}
C(__crtCompareStringA) { CompareStringCommon(c, false); }
C(__crtCompareStringW) { CompareStringCommon(c, true); }
// (locale, lcid, flags, src, srclen, dst, dstlen, code_page, ...): case mapping or an ordinal sort key (bytes).
void LCMapCommon(Ctx* c, bool wide) {
    uint32_t flags = Arg(c, 2), src = Arg(c, 3), dst = Arg(c, 5), cap = Arg(c, 6);
    int32_t n = int32_t(Arg(c, 4));
    std::u32string u = Units(src, n, wide);
    if (n < 0) u += U'\0';
    bool key = flags & 0x400;  // LCMAP_SORTKEY
    std::u32string out;
    for (char32_t v : u) {
        if (flags & 0x100) v = char32_t(towlower(wint_t(v)));
        if (flags & 0x200) v = char32_t(towupper(wint_t(v)));
        if (!wide && v > 255) v = '?';
        if (key && wide) out += v >> 8;
        out += key ? v & 0xff : v;
    }
    if (key && n >= 0) out += U'\0';
    if (!cap) return Return(c, uint32_t(out.size()));
    if (out.size() > cap) {
        SetLastError(122);  // ERROR_INSUFFICIENT_BUFFER
        return Return(c, 0);
    }
    for (uint32_t i = 0; i < out.size(); ++i) {
        if (wide && !key) W16(dst + 2 * i, uint16_t(out[i]));
        else W8(dst + i, uint8_t(out[i]));
    }
    Return(c, uint32_t(out.size()));
}
C(__crtLCMapStringA) { LCMapCommon(c, false); }
C(__crtLCMapStringW) { LCMapCommon(c, true); }
// (locale, info_type, src, count, out, code_page, lcid): CT_CTYPE1 only, other types fail (FALSE).
C(__crtGetStringTypeW) {
    if (Arg(c, 1) != 1) return Return(c, 0);
    uint32_t src = Arg(c, 2), out = Arg(c, 4);
    std::u32string u = Units(src, int32_t(Arg(c, 3)), true);
    if (int32_t(Arg(c, 3)) < 0) u += U'\0';
    for (uint32_t i = 0; i < u.size(); ++i) {
        uint32_t v = u[i];
        uint16_t m = 0x200;  // C1_DEFINED
        if (v < 128) m |= R16(CtypeTable() + 2 * v);
        else if (iswalpha(wint_t(v))) m |= iswupper(wint_t(v)) ? 0x101 : iswlower(wint_t(v)) ? 0x102 : 0x100;
        W16(out + 2 * i, m);
    }
    Return(c, 1);
}

// ---------------- paths ----------------
C(_splitpath_s) {
    char* out[4];
    size_t size[4];
    for (int i = 0; i < 4; ++i) out[i] = Str(Arg(c, 1 + 2 * i)), size[i] = Arg(c, 2 + 2 * i);
    ReturnErrno(c, crt::SplitPath<char>(Str(Arg(c, 0)), out, size));
}
C(_splitpath) {
    char* out[4];
    size_t size[4];
    for (int i = 0; i < 4; ++i) out[i] = Str(Arg(c, 1 + i)), size[i] = out[i] ? (i ? 256 : 3) : 0;
    crt::SplitPath<char>(Str(Arg(c, 0)), out, size);
    Return(c, 0);
}
C(_wsplitpath) {
    char16_t* out[4];
    size_t size[4];
    for (int i = 0; i < 4; ++i) out[i] = W(Arg(c, 1 + i)), size[i] = out[i] ? (i ? 256 : 3) : 0;
    crt::SplitPath<char16_t>(W(Arg(c, 0)), out, size);
    Return(c, 0);
}
C(_wmakepath) {
    std::u16string r = crt::MakePath<char16_t>(W(Arg(c, 1)), W(Arg(c, 2)), W(Arg(c, 3)), W(Arg(c, 4)));
    if (r.size() > 259) r.resize(259);  // _MAX_PATH
    memcpy(Ptr<void>(Arg(c, 0)), r.c_str(), 2 * (r.size() + 1));
    Return(c, 0);
}
C(_wfullpath) {
    uint32_t dst = Arg(c, 0), max = Arg(c, 2);
    std::string rel = WideToUtf8(Arg(c, 1));
    std::string full = FullGuestPath(rel.c_str());
    if (!rel.empty() && (rel.back() == '\\' || rel.back() == '/') && full.back() != '\\') full += '\\';
    uint32_t cap = uint32_t(full.size()) + 1, tmp = HeapAlloc(2 * cap);
    PutWideString(tmp, cap, full);
    uint32_t len = WLen(tmp);
    if (!dst) max = len >= 260 ? len + 1 : 260, dst = HeapAlloc(2 * max);
    if (len < max) {
        memcpy(Ptr<void>(dst), Ptr<void>(tmp), 2 * (len + 1));
    } else {
        Errno() = crt::kERANGE;
        dst = 0;
    }
    HeapFree(tmp);
    Return(c, dst);
}

// ---------------- files by name ----------------
std::string Host(uint32_t wide) { return HostPath(WideToUtf8(wide).c_str()); }
void Remove(Ctx* c, const std::string& host) {
    const int r = unlink(host.c_str());
    SaveFileLog("delete", host, r == 0);
    ReturnResult(c, r);
}
C(remove) { Remove(c, HostPath(Str(Arg(c, 0)))); }
C(_wremove) { Remove(c, Host(Arg(c, 0))); }
C(rename) {
    std::string from = HostPath(Str(Arg(c, 0))), to = HostPath(Str(Arg(c, 1)));
    struct stat st;
    if (stat(to.c_str(), &st) == 0) {  // Windows does not replace an existing file
        Errno() = EACCES;
        return Return(c, kFail);
    }
    const int r = rename(from.c_str(), to.c_str());
    SaveFileLog("rename from", from, r == 0);
    SaveFileLog("rename to", to, r == 0);
    ReturnResult(c, r);
}
C(_wchmod) {  // only _S_IWRITE (0x80) exists on Windows
    std::string p = Host(Arg(c, 0));
    struct stat st;
    if (stat(p.c_str(), &st) != 0) return ReturnResult(c, -1);
    ReturnResult(c, chmod(p.c_str(), (Arg(c, 1) & 0x80) ? st.st_mode | S_IWUSR : st.st_mode & ~mode_t(0222)));
}
C(tmpnam) {
    static uint32_t buf = 0, next = 0;
    if (!buf) buf = HeapAlloc(260);
    uint32_t out = Arg(c, 0) ? Arg(c, 0) : buf;
    snprintf(Str(out), 32, "C:\\Temp\\t%x.%x", uint32_t(getpid()), next++);
    Return(c, out);
}
C(_wstat64) { StatTo64(c, WideToUtf8(Arg(c, 0)), Arg(c, 1)); }

// _wfinddata64i32_t: attrib, pad, time_create/access/write (64), size (32), wchar_t name[260]; 560 bytes.
struct FindState {
    std::string dir, pattern;
    std::vector<std::string> names;
    size_t next = 0;
};
std::mutex g_find_mutex;
std::map<uint32_t, FindState> g_finds;
uint32_t g_next_find = 1;
bool FindNext(FindState& f, uint32_t out) {
    while (f.next < f.names.size()) {
        const std::string& n = f.names[f.next++];
        struct stat st;
        if (fnmatch(f.pattern.c_str(), n.c_str(), FNM_CASEFOLD) != 0 || stat((f.dir + "/" + n).c_str(), &st) != 0) continue;
        memset(Ptr<void>(out), 0, 560);
        W32(out, S_ISDIR(st.st_mode) ? 0x10 : (st.st_mode & S_IWUSR) ? 0x20 : 0x21);  // _A_SUBDIR, _A_ARCH, _A_RDONLY
        W64(out + 8, uint64_t(st.st_ctime));
        W64(out + 16, uint64_t(st.st_atime));
        W64(out + 24, uint64_t(st.st_mtime));
        W32(out + 32, uint32_t(st.st_size));
        PutWideString(out + 36, 260, n);
        return true;
    }
    return false;
}
C(_wfindfirst64i32) {
    std::string full = FullGuestPath(WideToUtf8(Arg(c, 0)).c_str());
    size_t slash = full.find_last_of('\\');
    FindState f;
    f.dir = HostPath(full.substr(0, slash + 1).c_str());
    f.pattern = full.substr(slash + 1);
    if (f.pattern == "*.*") f.pattern = "*";
    if (DIR* d = opendir(f.dir.c_str())) {
        while (dirent* e = readdir(d)) f.names.push_back(e->d_name);
        closedir(d);
    }
    if (!FindNext(f, Arg(c, 1))) {
        Errno() = ENOENT;
        return Return(c, kFail);
    }
    std::lock_guard<std::mutex> lock(g_find_mutex);
    g_finds[g_next_find] = std::move(f);
    Return(c, g_next_find++);
}
C(_wfindnext64i32) {
    std::lock_guard<std::mutex> lock(g_find_mutex);
    auto it = g_finds.find(Arg(c, 0));
    if (it == g_finds.end() || !FindNext(it->second, Arg(c, 1))) {
        Errno() = it == g_finds.end() ? crt::kEINVAL : ENOENT;
        return Return(c, kFail);
    }
    Return(c, 0);
}
C(_findclose) {
    std::lock_guard<std::mutex> lock(g_find_mutex);
    if (g_finds.erase(Arg(c, 0))) return Return(c, 0);
    Errno() = ENOENT;
    Return(c, kFail);
}

// ---------------- file descriptors (guest fd = host fd) ----------------
std::mutex g_text_mutex;
std::map<int, crt::TextStream> g_text_fds;  // descriptors opened in text mode
crt::TextStream* TextFd(int fd) {
    std::lock_guard<std::mutex> lock(g_text_mutex);
    auto it = g_text_fds.find(fd);
    return it == g_text_fds.end() ? nullptr : &it->second;
}
void Open(Ctx* c, const std::string& host) {
    uint32_t o = Arg(c, 1);
    int flags = (o & 3) == 1 ? O_WRONLY : (o & 3) == 2 ? O_RDWR : O_RDONLY;
    if (o & 0x8) flags |= O_APPEND;
    if (o & 0x100) flags |= O_CREAT;
    if (o & 0x200) flags |= O_TRUNC;
    if (o & 0x400) flags |= O_EXCL;
    int fd = open(host.c_str(), flags, (Arg(c, 2) & 0x80) ? 0644 : 0444);
    if (flags != O_RDONLY) SaveFileLog("write", host, fd >= 0);
    // _O_BINARY 0x8000, _O_TEXT 0x4000, else _fmode
    if (fd >= 0 && !(o & 0x8000) && ((o & 0x4000) || !(R32(FmodeAddr()) & 0x8000))) {
        std::lock_guard<std::mutex> lock(g_text_mutex);
        g_text_fds.insert_or_assign(fd, crt::TextStream(fd));
    }
    ReturnResult(c, fd);
}
C(_wopen) {
    const bool read = !(Arg(c, 1) & (3 | 0x100 | 0x200));  // not writing, _O_CREAT or _O_TRUNC
    Open(c, read ? HostReadPath(WideToUtf8(Arg(c, 0)).c_str()) : Host(Arg(c, 0)));
}
// The standard descriptors stay open: they are the host's own.
C(_close) {
    int fd = int(Arg(c, 0));
    {
        std::lock_guard<std::mutex> lock(g_text_mutex);
        g_text_fds.erase(fd);
    }
    ReturnResult(c, fd < 3 ? 0 : close(fd));
}
C(_read) {
    int fd = int(Arg(c, 0));
    crt::TextStream* t = TextFd(fd);
    ReturnResult(c, t ? t->Read(Str(Arg(c, 1)), Arg(c, 2)) : long(read(fd, Ptr<void>(Arg(c, 1)), Arg(c, 2))));
}
C(_write) {
    int fd = int(Arg(c, 0));
    crt::TextStream* t = TextFd(fd);
    ReturnResult(c, t ? t->Write(Str(Arg(c, 1)), Arg(c, 2)) : long(write(fd, Ptr<void>(Arg(c, 1)), Arg(c, 2))));
}
C(_commit) { ReturnResult(c, fsync(int(Arg(c, 0)))); }
C(_isatty) { Return(c, isatty(int(Arg(c, 0))) ? 0x40 : 0); }
void Seek(Ctx* c, int64_t off, int whence) {
    crt::TextStream* t = TextFd(int(Arg(c, 0)));
    off_t r = t ? t->Seek(off_t(off), whence) : lseek(int(Arg(c, 0)), off_t(off), whence);
    if (r < 0) Errno() = errno;
    Return64(c, uint64_t(int64_t(r)));
}
C(_lseek) { Seek(c, int32_t(Arg(c, 1)), int(Arg(c, 2))); }
C(_lseeki64) { Seek(c, int64_t(R64(c->esp + 8)), int(Arg(c, 3))); }
C(_tell) { Seek(c, 0, SEEK_CUR); }

// ---------------- FILE ----------------
void WideOpen(Ctx* c) { Return(c, OpenGuestFile(WideToUtf8(Arg(c, 0)).c_str(), WideToUtf8(Arg(c, 1)).c_str())); }
C(_wfopen) { WideOpen(c); }
C(_wfsopen) { WideOpen(c); }  // no share modes on the host
C(_fsopen) { Return(c, OpenGuestFile(Str(Arg(c, 0)), Str(Arg(c, 1)))); }
C(_wfopen_s) {
    if (!Arg(c, 0)) return ReturnErrno(c, crt::kEINVAL);
    uint32_t f = OpenGuestFile(WideToUtf8(Arg(c, 1)).c_str(), WideToUtf8(Arg(c, 2)).c_str());
    W32(Arg(c, 0), f);
    Return(c, f ? 0 : uint32_t(Errno()));
}
C(_fdopen) { Return(c, WrapGuestFile(int(Arg(c, 0)), Str(Arg(c, 1)))); }
C(freopen) {
    uint32_t guest = Arg(c, 2);
    FILE* old = HostFile(guest);
    if (!old) return Return(c, 0);
    uint32_t tmp = OpenGuestFile(Str(Arg(c, 0)), Str(Arg(c, 1)));
    // The host's own standard streams carry the host log: only the guest entry is redirected.
    if (old != stdin && old != stdout && old != stderr) fclose(old);
    if (!tmp) {
        RemapGuestFile(guest, nullptr);
        return Return(c, 0);
    }
    FILE* f = HostFile(tmp);
    memcpy(Ptr<void>(guest), Ptr<void>(tmp), 32);
    RemapGuestFile(tmp, nullptr);
    RemapGuestFile(guest, f);
    Return(c, guest);
}
C(_fileno) {  // text streams have no host descriptor of their own: the guest FILE keeps it
    if (!HostFile(Arg(c, 0))) {
        Errno() = crt::kEINVAL;
        return Return(c, kFail);
    }
    Return(c, R32(Arg(c, 0) + 16));
}
C(setvbuf) {  // (FILE*, buf, mode, size): the guest buffer is not used
    FILE* f = HostFile(Arg(c, 0));
    uint32_t mode = Arg(c, 2), size = Arg(c, 3);
    int host = mode == 0 ? _IOFBF : mode == 0x40 ? _IOLBF : mode == 4 ? _IONBF : -1;
    // Text streams stay unbuffered on the host side (ftell).
    bool text = f && f != stdin && f != stdout && f != stderr && !GuestFileBinary(Arg(c, 0));
    Return(c, f && host >= 0 && (text || setvbuf(f, nullptr, host, size) == 0) ? 0 : kFail);
}
C(fread_s) {  // (buf, bufsize, elem, count, FILE*)
    uint32_t buf = Arg(c, 0), bufsize = Arg(c, 1), elem = Arg(c, 2);
    uint64_t want = uint64_t(elem) * Arg(c, 3);
    FILE* f = HostFile(Arg(c, 4));
    if (!f || !want) return Return(c, 0);
    size_t n = fread(Ptr<void>(buf), 1, size_t(want < bufsize ? want : bufsize), f);
    if (want > bufsize && n == bufsize) {
        int next = getc(f);
        if (next != EOF) {
            ungetc(next, f);
            memset(Ptr<void>(buf), 0, bufsize);
            Errno() = crt::kERANGE;
            return Return(c, 0);
        }
    }
    Return(c, uint32_t(n / elem));
}
C(fgetc) {
    FILE* f = HostFile(Arg(c, 0));
    Return(c, f ? uint32_t(fgetc(f)) : kFail);
}
C(_fseeki64) {
    FILE* f = HostFile(Arg(c, 0));
    Return(c, f ? uint32_t(fseeko(f, off_t(R64(c->esp + 8)), int(Arg(c, 3)))) : kFail);
}
C(fgetpos) {
    FILE* f = HostFile(Arg(c, 0));
    off_t p = f ? ftello(f) : -1;
    if (p < 0) return ReturnErrno(c, crt::kEINVAL);
    W64(Arg(c, 1), uint64_t(p));
    Return(c, 0);
}
C(fsetpos) {
    FILE* f = HostFile(Arg(c, 0));
    if (!f || fseeko(f, off_t(R64(Arg(c, 1))), SEEK_SET) != 0) return ReturnErrno(c, crt::kEINVAL);
    Return(c, 0);
}
// Wide character I/O: UTF-16 units in binary files, one byte per unit in text files (C locale).
C(fgetwc) {
    FILE* f = HostFile(Arg(c, 0));
    int lo = f ? getc(f) : EOF;
    if (lo == EOF) return Return(c, 0xffff);
    if (!GuestFileBinary(Arg(c, 0))) return Return(c, uint32_t(lo));
    int hi = getc(f);
    Return(c, hi == EOF ? 0xffff : uint32_t(lo | hi << 8));
}
C(fputwc) {
    uint32_t ch = Arg(c, 0) & 0xffff;
    FILE* f = HostFile(Arg(c, 1));
    if (!f) return Return(c, 0xffff);
    bool binary = GuestFileBinary(Arg(c, 1));
    if (!binary && ch > 255) {
        Errno() = crt::kEILSEQ;
        return Return(c, 0xffff);
    }
    bool ok = putc(int(ch & 0xff), f) != EOF && (!binary || putc(int(ch >> 8), f) != EOF);
    Return(c, ok ? ch : 0xffff);
}
C(ungetwc) {
    uint32_t ch = Arg(c, 0) & 0xffff;
    FILE* f = HostFile(Arg(c, 1));
    if (!f || ch == 0xffff) return Return(c, 0xffff);
    bool binary = GuestFileBinary(Arg(c, 1));
    if (!binary && ch > 255) return Return(c, 0xffff);
    // glibc takes back more than one byte; high byte first, so the low one is read first.
    bool ok = (!binary || ungetc(int(ch >> 8), f) != EOF) && ungetc(int(ch & 0xff), f) != EOF;
    Return(c, ok ? ch : 0xffff);
}

// ---------------- formatted I/O ----------------
C(fscanf) {
    FILE* f = HostFile(Arg(c, 0));
    Return(c, f ? uint32_t(GuestScan("", f, Str(Arg(c, 1)), c->esp + 12, false)) : kFail);
}
C(fprintf_s) {
    std::string s = GuestFormat(Str(Arg(c, 1)), c->esp + 12);
    FILE* f = HostFile(Arg(c, 0));
    Return(c, f && fwrite(s.data(), 1, s.size(), f) == s.size() ? uint32_t(s.size()) : kFail);
}
C(wprintf) {
    std::string s = GuestFormatWide(WideToUtf8(Arg(c, 0)).c_str(), c->esp + 8);
    Log("wprintf: %s", s.c_str());
    Return(c, PutWideString(0, 0, s) - 1);
}
// Formats into a fresh guest block; returns it and its length in units.
uint32_t WideFormatted(uint32_t fmt, uint32_t args, uint32_t* len) {
    std::string s = GuestFormatWide(WideToUtf8(fmt).c_str(), args);
    uint32_t cap = uint32_t(s.size()) + 1, tmp = HeapAlloc(2 * cap);
    PutWideString(tmp, cap, s);
    *len = WLen(tmp);
    return tmp;
}
void WideFormatS(Ctx* c, uint32_t args) {  // swprintf_s: does not fit -> empty string, -1
    uint32_t buf = Arg(c, 0), size = Arg(c, 1), len, tmp = WideFormatted(Arg(c, 2), args, &len);
    if (len < size) {
        memcpy(Ptr<void>(buf), Ptr<void>(tmp), 2 * (len + 1));
    } else {
        if (size) W16(buf, 0);
        Errno() = crt::kERANGE;
        len = kFail;
    }
    HeapFree(tmp);
    Return(c, len);
}
C(swprintf_s) { WideFormatS(c, c->esp + 16); }
C(vswprintf_s) { WideFormatS(c, Arg(c, 3)); }
C(_vsnwprintf) {  // no terminator when the result fills the buffer, -1 when it does not fit
    uint32_t buf = Arg(c, 0), size = Arg(c, 1), len, tmp = WideFormatted(Arg(c, 2), Arg(c, 3), &len);
    if (buf && size) memcpy(Ptr<void>(buf), Ptr<void>(tmp), 2 * size_t(len < size ? len + 1 : size));
    HeapFree(tmp);
    Return(c, !buf || len <= size ? len : kFail);
}

// ---------------- processes: never run ----------------
C(system) {
    if (!Arg(c, 0)) return Return(c, 0);  // no command processor
    Log("system(%s): not supported", Str(Arg(c, 0)));
    Errno() = ENOENT;
    Return(c, kFail);
}
C(_spawnlp) {
    Log("_spawnlp(%s): not supported", Str(Arg(c, 1)));
    Errno() = ENOENT;
    Return(c, kFail);
}
#undef C

#define E(name) {"msvcr90.dll", #name, m_##name}
const ImportDef kCrt80[] = {
    E(_wassert), E(_invalid_parameter_noinfo), E(_calloc_crt), E(_realloc_crt), E(_msize),
    E(_get_heap_handle), E(strlen), E(memcmp), E(_mbscmp), E(_mbsnbcpy), E(strncat_s), E(strtok_s), E(_isctype),
    E(isleadbyte), E(_itoa), E(_ui64toa_s), E(_strtoi64), E(mbstowcs), E(mbstowcs_s), E(wcstombs_s), E(wctomb),
    E(bsearch), E(qsort_s), E(ldiv), E(_CItan), E(_CIatan), E(_CIatan2), E(_ftol), E(atan2), E(cos), E(exp), E(log),
    E(pow), E(sin), E(sqrt), E(tan), E(clock), E(_difftime64), E(_localtime32), E(asctime), E(_ctime64), E(_Getdays),
    E(_Getmonths), E(_Gettnames), E(_Strftime), E(___lc_handle_func), E(___lc_codepage_func),
    E(___lc_collate_cp_func), E(___mb_cur_max_l_func), E(__pctype_func), E(_create_locale), E(_free_locale),
    E(_get_osplatform), E(__crtCompareStringA), E(__crtCompareStringW), E(__crtLCMapStringA), E(__crtLCMapStringW),
    E(__crtGetStringTypeW), E(_splitpath_s), E(_splitpath), E(_wsplitpath), E(_wmakepath), E(_wfullpath), E(remove),
    E(_wremove), E(rename), E(_wchmod), E(tmpnam), E(_wstat64), E(_wfindfirst64i32), E(_wfindnext64i32),
    E(_findclose), E(_close), E(_read), E(_write), E(_commit), E(_isatty), E(_lseek), E(_lseeki64), E(_tell),
    E(_wfopen), E(_wfsopen), E(_fsopen), E(_wfopen_s), E(_fdopen), E(freopen), E(_fileno), E(setvbuf), E(fread_s),
    E(fgetc), E(_fseeki64), E(fgetpos), E(fsetpos), E(fgetwc), E(fputwc), E(ungetwc), E(fscanf), E(fprintf_s),
    E(wprintf), E(swprintf_s), E(vswprintf_s), E(_vsnwprintf), E(system), E(_spawnlp),
    {"msvcr90.dll", "?_wopen@@YAHPB_WHH@Z", m__wopen},
    {"msvcr90.dll", "??_U@YAPAXI@Z", m_op_new_array}, {"msvcr90.dll", "??_V@YAXPAX@Z", m_op_delete_array},
    {"msvcr90.dll", "?_set_new_handler@@YAP6AHI@ZP6AHI@Z@Z", m__set_new_handler}, {"msvcr90.dll", "?_set_new_mode@@YAHH@Z", m__set_new_mode},
    {"msvcr90.dll", "??0exception@std@@QAE@XZ", m_exception_ctor}, {"msvcr90.dll", "??0exception@std@@QAE@ABQBD@Z", m_exception_ctor_str},
    {"msvcr90.dll", "??0exception@std@@QAE@ABQBDH@Z", m_exception_ctor_static}, {"msvcr90.dll", "??0exception@std@@QAE@ABV01@@Z", m_exception_copy},
    {"msvcr90.dll", "??1exception@std@@UAE@XZ", m_exception_dtor}, {"msvcr90.dll", "?what@exception@std@@UBEPBDXZ", m_exception_what},
    {"msvcr90.dll", "exception::scalar_deleting_dtor", m_exception_delete},  // vtable slot, not an export
    {"msvcr90.dll", "??0bad_cast@std@@QAE@PBD@Z", m_bad_cast_ctor}, {"msvcr90.dll", "??0bad_cast@std@@QAE@ABV01@@Z", m_bad_cast_copy},
    {"msvcr90.dll", "??1bad_cast@std@@UAE@XZ", m_exception_dtor}, {"msvcr90.dll", "??1type_info@@UAE@XZ", m_type_info_destroy},
};
#undef E
ImportRegistrar g_crt80(kCrt80);

const DataImportDef kCrt80Data[] = {
    {"msvcr90.dll", "_acmdln", d_acmdln},   {"msvcr90.dll", "_adjust_fdiv", d_adjust_fdiv},
    {"msvcr90.dll", "_iob", CrtIob},        {"msvcr90.dll", "_pctype", d_pctype},
    {"msvcr90.dll", "__argc", d_argc},      {"msvcr90.dll", "__argv", d_argv},
    {"msvcr90.dll", "__mb_cur_max", d_mb_cur_max},
    {"msvcr90.dll", "__pioinfo", d_pioinfo}, {"msvcr90.dll", "__badioinfo", d_badioinfo},
};
const bool g_crt80_data = (RegisterDataImports(kCrt80Data, sizeof(kCrt80Data) / sizeof(kCrt80Data[0])), true);

}  // namespace
}  // namespace native
