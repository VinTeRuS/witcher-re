// Native f_00a8b1e0: the particle emitters' animation evaluation (~1500 calls a frame in an outdoor scene), with the
// callees it uses: f_00a8a790, f_00a8ab70, f_00a89b90, f_00a89e80, f_00a88060, f_00a89260 and the lazy caches of
// f_00a95810 / f_00a885a0. WITCHERRE_ANIM_NATIVE=1 native (default), 2 shadow (run both, compare every written byte), 0 original.
//
// Anything unusual (no animation data, a container the original would report as invalid, the unused flags path to
// f_00a8af50) runs the original from the start: every output depends only on the inputs, so a partial native run is
// simply overwritten.
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "guest.h"
#include "runtime_fp.h"

#if defined(__clang__)
#pragma clang fp contract(off)  // the guest code never fuses a multiply with an add
#endif

using namespace native;

extern "C" void __real_f_00a8b1e0(Ctx* c);
extern "C" void f_00a95810(Ctx* c);

namespace {

template <typename T>
T& M(uint32_t a) { return *Ptr<T>(a); }
uint32_t U(uint32_t a) { return M<uint32_t>(a); }
uint16_t H(uint32_t a) { return M<uint16_t>(a); }
uint8_t B(uint32_t a) { return M<uint8_t>(a); }
float F(uint32_t a) { return M<float>(a); }

constexpr uint32_t kBlend = 0x11c1ea0, kZeroT = 0xb41e88, kNoFrame = 0xb50128;

bool Blend(uint32_t self) { return B(kBlend) && U(self + 0x4c) && (int32_t)U(U(self + 0x4c) + 8) > 0; }
float Time(uint32_t self) {
    uint32_t t = U(self + 0x34);
    return t ? F(t + 0x10) : F(U(self) + 0x14);
}

// f_00a88060: time -> frame index, blend weight and the two blend values.
void Frames(Ctx* c, float t, uint32_t count, float a2, float a3, float a4, float a5, float* wa, float* wb,
            uint16_t* ia, uint16_t* ib) {
    const float one = F(0xb41ec8);
    float x2 = one - t, x4 = (float)(int32_t)(count & 0xffff), x3 = one / x4, x1 = x2 / x3;
    uint32_t si = (uint32_t)RecompTruncF32(x1);
    x1 = x1 - (float)(int32_t)si;
    if (x1 >= F(0xb41ec4)) si++;
    float m = (float)(int32_t)(si & 0xffff) * x3;
    float rem = x2 - m;
    if ((uint16_t)si != 0 && (uint16_t)si != (uint16_t)count && !(fabs((double)rem) > (double)a2)) {
        float q = (a2 - rem) / (a2 * F(0xb41ebc));
        float s4 = one - q;
        float d = one - a3;
        float e = (s4 - a3) / d;
        float s14 = one - e;
        if (!(one > s14)) s14 = one;
        uint16_t cw = c->fpu_cw;
        *ia = (uint16_t)(si - 1);
        float s10 = (float)X87PrecisionCW(cw, (double)F(kNoFrame) - (double)a5);
        double p = std::pow(X87PrecisionCW(cw, 1.0 - (double)s14), (double)a4);
        p = X87PrecisionCW(cw, p * (double)s10);
        float w = s4 / d;
        *wa = (float)X87PrecisionCW(cw, p + (double)a5);
        float s = w;
        if (!(one > s)) s = one;
        *ib = (uint16_t)si;
        p = std::pow(X87PrecisionCW(cw, 1.0 - (double)s), (double)a4);
        p = X87PrecisionCW(cw, p * (double)s10);
        *wb = (float)X87PrecisionCW(cw, p + (double)a5);
        return;
    }
    *wa = a5;
    uint16_t i = (uint16_t)RecompTruncF32(x2 * x4), last = (uint16_t)(count - 1);
    if (!((int16_t)i < (int16_t)last)) i = last;
    *ia = i;
    *wb = F(kNoFrame);
    *ib = 0xffff;
}

// std::vector at `v`: its data, or 0 when empty.
uint32_t Data(uint32_t v, int shift) {
    uint32_t begin = U(v);
    return begin && ((int32_t)(U(v + 4) - begin) >> shift) ? begin : 0;
}
// Element i of the 16-byte entries whose begin/end pointers are at `v`; 0 where the original calls _invalid_parameter_noinfo.
uint32_t Entry(uint32_t v, uint32_t i) {
    uint32_t begin = U(v);
    return begin && i < (uint32_t)((int32_t)(U(v + 4) - begin) >> 4) ? begin + i * 16 : 0;
}

// f_00a8a790 (data at self+4, out) and f_00a8ab70 (data at self+0x5c, out + 0x3c).
bool Keys(Ctx* c, uint32_t self, uint32_t d, uint32_t out, uint32_t frame, uint32_t countAt) {
    if (!d) return false;
    uint32_t first = U(d + 0x64);
    M<uint16_t>(out + 0x10) = (uint16_t)((first ? (uint32_t)((int32_t)(U(d + 0x68) - first) >> 2) : 0) / 3);
    static const uint16_t kVec[8][2] = {{0x54, 0x14}, {0x64, 0x24}, {0x84, 0x18}, {0x94, 0x1c},
                                        {0xa4, 0x20}, {0xb4, 0x28}, {0xe4, 0x2c}, {0xf4, 0x30}};
    for (auto& v : kVec) M<uint32_t>(out + v[1]) = Data(d + v[0], 2);
    M<uint32_t>(out + 0x34) = Data(d + 0x104, 0);

    uint16_t ax = (uint16_t)frame;
    if (ax == 0xffff) {
        float t = Time(self);
        int32_t n = H(countAt);
        ax = (uint16_t)RecompTruncF32((F(0xb41ec8) - t) * (float)n);
        if ((int16_t)ax == n) ax--;
    }
    uint32_t i = ax;
    M<uint32_t>(out) = (uint32_t)(int32_t)(int16_t)ax;

    // f_00a8a6b0
    uint16_t len = 0;
    if ((int16_t)ax > -1) {
        uint32_t e = Entry(d + 0x44, (uint32_t)(int32_t)(int16_t)ax);
        if (!e) return false;
        uint32_t p = U(e + 4);
        if (p) len = (uint16_t)((int32_t)(U(e + 8) - p) >> 2);
    }
    M<uint16_t>(out + 4) = len;
    // f_00a8a710
    uint32_t r = 0;
    if ((int16_t)ax >= 0 && (int16_t)ax < (int32_t)H(d + 0x18)) {
        uint32_t e = Entry(d + 0x34, i);
        if (!e) return false;
        uint32_t p = U(e + 4);
        if (p && ((int32_t)(U(e + 8) - p) >> 1)) r = p;
    }
    M<uint32_t>(out + 8) = r;
    // f_00a92e10
    uint32_t e = Entry(d + 0x44, i);
    if (!e) return false;
    uint32_t p = U(e + 4);
    M<uint32_t>(out + 0xc) = p && ((int32_t)(U(e + 8) - p) >> 2) ? p : 0;

    if (!Blend(self)) {
        M<float>(out + 0x38) = (float)B(self + 0x44);
        return true;
    }
    uint32_t n = (uint16_t)(H(U(self) + 0xb4) + 1);
    float wa = F(kZeroT), wb = 0, a5 = (float)B(self + 0x44);
    uint16_t ia = 0xffff, ib = (uint16_t)frame;
    Frames(c, Time(self), n, F(self + 0x1c), F(self + 0x28), F(self + 0x20), a5, &wa, &wb, &ia, &ib);
    int32_t k = (int16_t)ia;
    if (k == (int32_t)n - 2) {
        M<float>(out + 0x38) = wa;
    } else if (k == (int32_t)n - 1) {
        M<uint32_t>(out) = 0xffffffff;
        M<float>(out + 0x38) = F(kNoFrame);
    } else {
        M<float>(out + 0x38) = a5;
    }
    return true;
}

// f_00a95810: copies frame `idx`'s 60-byte record to dst, building it first (the original does that) if needed.
void Pose(Ctx* c, uint32_t self, uint32_t dst, uint32_t idx, float ang1, float ang2, float f) {
    uint32_t recs = U(self + 0x2c);
    uint16_t si = (uint16_t)idx;
    if (!recs || si >= H(self + 0x28) || !U(self + 0x10) || !U(self + 0x24) || !U(self + 0x20) || !U(self + 4) ||
        !U(self + 0xc))
        return;
    uint32_t rec = recs + si * 68u;
    if (B(rec + 0x3c)) {
        memmove(Ptr<void>(dst), Ptr<void>(rec), 60);
        M<uint32_t>(dst + 8) = si;
        M<uint8_t>(dst) = 1;
        return;
    }
    const uint32_t esp = c->esp, ecx = c->ecx;
    auto push = [c](uint32_t v) { c->esp -= 4, M<uint32_t>(c->esp) = v; };
    auto pushf = [&push](float v) {
        uint32_t u;
        memcpy(&u, &v, 4);
        push(u);
    };
    pushf(f), pushf(ang2), pushf(ang1), push(idx), push(dst);
    push(0x00a89c42);
    c->ecx = self;
    f_00a95810(c);
    c->esp = esp, c->ecx = ecx;
}

// f_00a89b90
void Poses(Ctx* c, uint32_t self, uint32_t out, uint32_t frame) {
    uint32_t cnt = H(U(self) + 0xb4);
    uint32_t n = (uint16_t)(cnt + (Blend(self) ? 1 : 0));
    uint16_t cw = c->fpu_cw;
    float ang1 = (float)X87PrecisionCW(
        cw, X87PrecisionCW(cw, atan2((double)F(0xc4f90c), (double)F(0xc4f908))) * (double)F(0xbded10));
    float ang2 = (float)X87PrecisionCW(cw, std::asin((double)F(0xc4f910)) * (double)F(0xb582d4));
    const float f = F(self + 0x24), a5 = (float)B(self + 0x44);
    auto whole = [&](uint32_t idx) {
        Pose(c, U(self + 8), out + 0x78, idx, ang1, ang2, f);
        M<uint8_t>(out + 0x78) = 1;
        M<float>(out + 0x7c) = a5;
        M<uint8_t>(out + 0xb4) = 0;
    };
    if ((int16_t)frame > -1) return whole(frame);
    uint32_t mode = U(self + 0x18);
    if (mode == 1) {
        float wa = F(kZeroT), wb = F(kZeroT);
        uint16_t ia = 0xffff, ib = 0xffff;
        Frames(c, Time(self), n, F(self + 0x1c), F(self + 0x28), F(self + 0x20), a5, &wa, &wb, &ia, &ib);
        // the original passes the whole dword: the upper half is still the -1 the slot was filled with
        bool use = ia != 0xffff && (int16_t)ia < (int32_t)cnt;
        M<uint8_t>(out + 0x78) = use;
        if (use) {
            Pose(c, U(self + 8), out + 0x78, 0xffff0000u | ia, ang1, ang2, f);
            M<float>(out + 0x7c) = wa;
        }
        use = ib != 0xffff && (int16_t)ib < (int32_t)cnt;
        M<uint8_t>(out + 0xb4) = use;
        if (use) {
            Pose(c, U(self + 8), out + 0xb4, 0xffff0000u | ib, ang1, ang2, f);
            M<float>(out + 0xb8) = wb;
        }
        return;
    }
    if (mode == 3) return whole(0);
    // f_00a89260
    uint32_t k = Blend(self) ? (uint32_t)H(U(self) + 0xb4) + 1 : H(U(self) + 0xb4);
    float t = Time(self);  // called with [0xb41e88], which means "the current time"
    uint32_t r = (uint16_t)RecompTruncF32((F(0xb41ec8) - t) * (float)(int32_t)k);
    if (r == k) r = (r + 0xffff) & 0xffff;
    if (r < cnt)
        whole(r);
    else
        M<uint8_t>(out + 0xb4) = 0;
}

// f_00a885a0
void Matrix(uint32_t m, float a0, float a1) {
    if (B(m + 0x30)) return;
    for (int i = 0; i < 12; i++) M<float>(m + i * 4) = F(0xc4fc88 + i * 4) * (i % 3 == 2 ? a1 : a0);
    M<uint8_t>(m + 0x30) = 1;
}

// f_00a89e80
void Current(Ctx* c, uint32_t self, uint32_t out) {
    if (!Blend(self)) {
        M<uint8_t>(out + 0xf0) = M<uint8_t>(out + 0x100) = M<uint8_t>(out + 0x110) = 0;
        return;
    }
    uint32_t n = (uint16_t)(H(U(self) + 0xb4) + 1);
    const float zero = F(kZeroT);
    float wa = zero, wb = zero;
    uint16_t ia = 0xffff, ib = 0xffff;
    Frames(c, Time(self), n, F(self + 0x1c), F(self + 0x28), F(self + 0x20), (float)B(self + 0x44), &wa, &wb, &ia, &ib);
    float v = zero;
    if ((int16_t)ia == (int32_t)n - 1)
        v = wa;
    else if ((int16_t)ib == (int32_t)n - 1)
        v = wb;
    M<float>(out + 0xfc) = v;
    bool on = !(v == zero);
    M<uint8_t>(out + 0xf0) = on;
    if (on) {
        uint32_t p = U(self + 0x40), m = U(self + 0x14);
        Matrix(m, F(p + 0x18), F(p + 0x14));
        M<uint32_t>(out + 0xf8) = m;
        M<uint32_t>(out + 0xf4) = U(U(self + 0x4c) + 0xc);
    }
    M<uint8_t>(out + 0x100) = 0;
    if (!B(self + 0x69)) {
        M<uint8_t>(out + 0x110) = 0;
        return;
    }
    v = F(out + 0xfc);
    M<uint32_t>(out + 0x118) = self + 0x6c;
    uint32_t d = U(self + 0x4c);
    M<uint32_t>(out + 0x114) = U(d + 8) * 32 + U(d + 0xc) - 0x20;
    M<float>(out + 0x11c) = v;
    M<uint8_t>(out + 0x110) = v >= F(0xb41f60);
    M<float>(out + 0x11c) = F(0xc4f89c);
}

bool Eval(Ctx* c) {
    const uint32_t self = c->ecx, out = U(c->esp + 4), flags = U(c->esp + 8);
    const bool current = flags & 8;
    if (current && B(self + 0x68) && !(flags & 0x10)) return false;  // f_00a8af50, never seen
    if ((flags & 1) && !Keys(c, self, U(self + 4), out, U(c->esp + 12), U(self) + 0x70)) return false;
    if ((flags & 2) && !Keys(c, self, U(self + 0x5c), out + 0x3c, U(c->esp + 16), self + 0x60)) return false;
    if (flags & 4) Poses(c, self, out, U(c->esp + 20));
    if (current) Current(c, self, out);
    return true;
}

void Native(Ctx* c) {
    if (!Eval(c)) return __real_f_00a8b1e0(c);
    c->ret_target = U(c->esp);
    c->esp += 4 + 20;
}

constexpr uint32_t kOut = 0x120, kMat = 0x34;

void Shadow(Ctx* c) {
    static uint64_t calls, bad, fell;
    const uint32_t self = c->ecx, out = U(c->esp + 4), mat = U(self + 0x14);
    uint8_t out0[kOut], out1[kOut], mat0[kMat] = {}, mat1[kMat] = {};
    memcpy(out0, Ptr<void>(out), kOut);
    if (mat) memcpy(mat0, Ptr<void>(mat), kMat);
    const Ctx saved = *c;
    if (!Eval(c)) fell++;
    memcpy(out1, Ptr<void>(out), kOut);
    if (mat) memcpy(mat1, Ptr<void>(mat), kMat);
    memcpy(Ptr<void>(out), out0, kOut);
    if (mat) memcpy(Ptr<void>(mat), mat0, kMat);
    const uint32_t top = c->st_top;
    *c = saved;
    __real_f_00a8b1e0(c);
    bool diff = memcmp(out1, Ptr<void>(out), kOut) || (mat && memcmp(mat1, Ptr<void>(mat), kMat)) || top != c->st_top;
    if (diff && bad++ < 20) {
        for (uint32_t i = 0; i < kOut; i += 4)
            if (memcmp(out1 + i, Ptr<void>(out + i), 4)) {
                uint32_t a;
                memcpy(&a, out1 + i, 4);
                Log("anim shadow: self %08x out+0x%x native %08x original %08x", self, i, a, U(out + i));
            }
        Log("anim shadow: differs (mode %u)", U(self + 0x18));
    }
    if (++calls % 500000 == 0)
        Log("anim shadow: %llu calls, %llu differ, %llu left to the original", (unsigned long long)calls,
            (unsigned long long)bad, (unsigned long long)fell);
}

int Mode() {
    static const int mode = SettingInt("anim_native", 1);
    return mode;
}

}  // namespace

extern "C" void __wrap_f_00a8b1e0(Ctx* c) {
    switch (Mode()) {
        case 1: return Native(c);
        case 2: return Shadow(c);
        default: return __real_f_00a8b1e0(c);
    }
}
