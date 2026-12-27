// The mip levels a DXT5 file lacks, bit for bit as d3dx9_35 builds them (D3DXFilterTexture, box filter): each level is
// the 2x2 average of the decoded compressed level above, packed again by D3DX's DXT5 encoder. The recompiled D3DX takes
// seconds of a level load for this. Transcribed from d3dx9_35: decoders 0060a808/0060a64e, box 006059b6, encoder
// 0060abce (alpha, with 006092c7) and 00609c49 (colour, with 0060960d); no dithering, no colour key. Its x87 runs in
// double precision (cw 027f): arithmetic in double, each stored value rounded to float.
#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

#include "parallel.h"

#ifdef __clang__
#pragma clang fp contract(off)  // (gcc: no FMA on plain x86-64)
#endif

namespace dxt_mips {

using F = float;
using D = double;

struct Px { F v[4]; };  // r, g, b, a

inline F R(D x) { return F(x); }  // a store to memory
constexpr F k31 = 1.0f / 31, k63 = 1.0f / 63, k255 = 1.0f / 255, kThird = 1.0f / 3, kSeventh = 1.0f / 7;

inline void Rgb565(uint32_t c, F o[4]) {
    o[0] = R(D(c >> 11) * k31), o[1] = R(D(c >> 5 & 63) * k63), o[2] = R(D(c & 31) * k31), o[3] = 1;
}

inline void Decode(const uint8_t* b, Px px[16]) {
    F col[4][4];
    const uint32_t c0 = uint32_t(b[8] | b[9] << 8), c1 = uint32_t(b[10] | b[11] << 8);
    Rgb565(c0, col[0]);
    Rgb565(c1, col[1]);
    for (int k = 0; k < 4; ++k) {
        const D d = D(col[1][k]) - col[0][k];
        if (c0 > c1) {
            col[2][k] = R(col[0][k] + d * D(kThird));
            col[3][k] = R(col[0][k] + d * D(2.0f / 3));
        } else {
            col[2][k] = R(col[0][k] + d * 0.5);
            col[3][k] = 0;
        }
    }
    F a[8];
    a[0] = R(D(b[0]) * k255), a[1] = R(D(b[1]) * k255);
    const int steps = b[0] > b[1] ? 7 : 5;
    const F scale = b[0] > b[1] ? kSeventh : 0.2f;
    for (int i = 1; i < steps; ++i) a[i + 1] = R((D(steps - i) * a[0] + D(i) * a[1]) * scale);
    if (steps == 5) a[6] = 0, a[7] = 1;
    uint32_t idx;
    memcpy(&idx, b + 12, 4);
    uint64_t bits = 0;
    memcpy(&bits, b + 2, 6);
    for (int i = 0; i < 16; ++i) {
        memcpy(px[i].v, col[idx >> (2 * i) & 3], 12);
        px[i].v[3] = a[bits >> (3 * i) & 7];
    }
}

// The two ends of an alpha block's interpolation that fit the values best.
inline void OptimizeAlpha(const F p[16], int steps, F* out_lo, F* out_hi) {
    static const F c6[6] = {1.0f, 0.8f, 0.6f, 0.4f, 0.2f, 0.0f}, d6[6] = {0.0f, 0.2f, 0.4f, 0.6f, 0.8f, 1.0f};
    static const F c8[8] = {1.0f, 0x1.b6db6ep-1f, 0x1.6db6dcp-1f, 0x1.24924ap-1f, 0x1.b6db6ep-2f, 0x1.24924ap-2f, 0x1.24924ap-3f, 0.0f};
    // (the last one is D3DX's: 8/7, not 1)
    static const F d8[8] = {0.0f, 0x1.24924ap-3f, 0x1.24924ap-2f, 0x1.b6db6ep-2f, 0x1.24924ap-1f, 0x1.6db6dcp-1f, 0x1.b6db6ep-1f, 0x1.24924ap+0f};
    const F *C = steps == 6 ? c6 : c8, *Dt = steps == 6 ? d6 : d8;
    F lo = 1, hi = 0;
    for (int i = 0; i < 16; ++i) {
        if (p[i] < lo && (steps == 8 || p[i] > 0)) lo = p[i];
        if (p[i] > hi && (steps == 8 || p[i] < 1)) hi = p[i];
    }
    if (steps == 6 && lo == hi) hi = 1;
    const F top = F(steps - 1);
    for (int it = 0; it < 8; ++it) {
        if (D(hi) - lo < D(1.0f / 256)) break;
        const F scale = R(top / (D(hi) - lo));
        F s[8];
        for (int i = 0; i < steps; ++i) s[i] = R(D(Dt[i]) * hi + D(C[i]) * lo);
        F dx = 0, dy = 0, d2x = 0, d2y = 0;
        for (int n = 0; n < 16; ++n) {
            const F dot = R((D(p[n]) - lo) * scale);
            int at;
            if (!(dot > 0)) {
                if (steps == 6 && R(D(lo) * 0.5) >= p[n]) continue;
                at = 0;
            } else if (!(top > dot)) {
                if (steps == 6 && R((D(hi) + 1.0) * 0.5) <= p[n]) continue;
                at = steps - 1;
            } else {
                at = int(R(D(dot) + 0.5));
            }
            if (at >= steps) continue;
            const F diff = R(D(p[n]) - s[at]);
            dx = R(D(diff) * C[at] + dx);
            d2x = R(D(C[at]) * C[at] + d2x);
            dy = R(D(Dt[at]) * diff + dy);
            d2y = R(D(Dt[at]) * Dt[at] + d2y);
        }
        if (d2x > 0) lo = R(lo - D(dx) / d2x);
        if (d2y > 0) hi = R(hi - D(dy) / d2y);
        if (hi < lo) { const F t = lo; lo = hi, hi = t; }
        if (D(dx) * dx < D(1.0f / 64) && D(dy) * dy < D(1.0f / 64)) break;
    }
    *out_lo = lo < 0 ? 0 : lo > 1 ? 1 : lo;
    *out_hi = hi < 0 ? 0 : hi > 1 ? 1 : hi;
}

inline void EncodeAlpha(const Px px[16], uint8_t out[8]) {
    F q[16], mn = px[0].v[3], mx = px[0].v[3];
    for (int i = 0; i < 16; ++i) {
        const F a = px[i].v[3];
        q[i] = R(D(int(R(D(a) * 255.0 + 0.5))) * k255);
        if (mn > q[i]) mn = q[i];
        else if (mx < q[i]) mx = q[i];
    }
    memset(out + 2, 0, 6);
    if (mn == 1) {
        out[0] = out[1] = 255;
        return;
    }
    const int steps = mn == 0 || mx == 1 ? 6 : 8;
    F lo, hi;
    OptimizeAlpha(q, steps, &lo, &hi);
    const uint8_t al = uint8_t(int(R(D(lo) * 255.0 + 0.5))), ah = uint8_t(int(R(D(hi) * 255.0 + 0.5)));
    const F fl = R(D(al) * k255), fh = R(D(ah) * k255);
    if (steps == 8 && al == ah) {
        out[0] = al, out[1] = ah;
        return;
    }
    F s[8];
    static const uint8_t map6[6] = {0, 2, 3, 4, 5, 1}, map8[8] = {0, 2, 3, 4, 5, 6, 7, 1};
    const uint8_t* map;
    if (steps == 6) {
        out[0] = al, out[1] = ah, s[0] = fl, s[1] = fh, map = map6;
        for (int i = 1; i < 5; ++i) s[i + 1] = R((D(5 - i) * s[0] + D(i) * s[1]) * 0.2f);
        s[6] = 0, s[7] = 1;
    } else {
        out[0] = ah, out[1] = al, s[0] = fh, s[1] = fl, map = map8;
        for (int i = 1; i < 7; ++i) s[i + 1] = R((D(7 - i) * s[0] + D(i) * s[1]) * kSeventh);
    }
    const F top = F(steps - 1), scale = s[0] != s[1] ? R(top / (D(s[1]) - s[0])) : 0;
    for (int half = 0; half < 2; ++half) {
        uint32_t bits = 0;
        for (int i = half * 8; i < half * 8 + 8; ++i) {
            const F a = px[i].v[3], dot = R((D(a) - s[0]) * scale);
            uint32_t at;
            if (!(dot > 0)) at = steps == 6 && !(D(s[0]) * 0.5 < a) ? 6 : 0;
            else if (!(top > dot)) at = steps == 6 && !((D(s[1]) + 1.0) * 0.5 > a) ? 7 : 1;
            else at = map[int(R(D(dot) + 0.5))];
            bits = bits >> 3 | at << 21;
        }
        out[2 + 3 * half] = uint8_t(bits), out[3 + 3 * half] = uint8_t(bits >> 8), out[4 + 3 * half] = uint8_t(bits >> 16);
    }
}

inline F Len2(F r, F g, F b) { return R(D(g) * g + D(r) * r + D(b) * b); }

// The two ends of a colour block's interpolation (of weighted colours). False: D3DX would read before its tables.
inline bool OptimizeRgb(const F p[16][3], const F w[3], F x[3], F y[3]) {
    static const F C[4] = {1.0f, 0x1.555556p-1f, 0x1.555556p-2f, 0.0f}, Dt[4] = {0.0f, 0x1.555556p-2f, 0x1.555556p-1f, 1.0f};
    for (int k = 0; k < 3; ++k) x[k] = w[k], y[k] = 0;
    for (int i = 0; i < 16; ++i)
        for (int k = 0; k < 3; ++k) {
            if (x[k] > p[i][k]) x[k] = p[i][k];
            if (y[k] < p[i][k]) y[k] = p[i][k];
        }
    F ab[3];
    for (int k = 0; k < 3; ++k) ab[k] = R(D(y[k]) - x[k]);
    const F len = Len2(ab[0], ab[1], ab[2]);
    if (!(0x1p-126f < len)) return true;
    const F inv = R(1.0 / len);
    F dir[3], mid[3], fd[4] = {};
    for (int k = 0; k < 3; ++k) dir[k] = R(D(inv) * ab[k]), mid[k] = R((D(y[k]) + x[k]) * 0.5);
    for (int i = 0; i < 16; ++i) {
        F t[3];
        for (int k = 0; k < 3; ++k) t[k] = R((D(p[i][k]) - mid[k]) * dir[k]);
        const D rg = D(t[1]) + t[0], gr = D(t[0]) - t[1];
        const F f[4] = {R(D(t[2]) + rg), R(rg - t[2]), R(D(t[2]) + gr), R(gr - t[2])};
        for (int n = 0; n < 4; ++n) fd[n] = R(D(f[n]) * f[n] + fd[n]);
    }
    int best = 0;
    F fmax = fd[0];
    for (int n = 1; n < 4; ++n)
        if (fmax < fd[n]) fmax = fd[n], best = n;
    if (best & 2) { const F t = x[1]; x[1] = y[1], y[1] = t; }
    if (best & 1) { const F t = x[2]; x[2] = y[2], y[2] = t; }
    if (len < 1.0f / 4096) return true;
    const F top = 3;
    for (int it = 0; it < 8; ++it) {
        F st[4][3];
        for (int i = 0; i < 4; ++i)
            for (int k = 0; k < 3; ++k) st[i][k] = R(D(C[i]) * x[k] + D(y[k]) * Dt[i]);
        F dir2[3];
        for (int k = 0; k < 3; ++k) dir2[k] = R(D(y[k]) - x[k]);
        const F l = Len2(dir2[0], dir2[1], dir2[2]);
        if (l < 1.0f / 4096) break;
        const F scale = R(top / D(l));
        for (int k = 0; k < 3; ++k) dir2[k] = R(D(scale) * dir2[k]);
        F dx[3] = {}, dy[3] = {}, d2x = 0, d2y = 0;
        for (int i = 0; i < 16; ++i) {
            const F dot = R((D(p[i][1]) - x[1]) * dir2[1] + (D(p[i][0]) - x[0]) * dir2[0] + (D(p[i][2]) - x[2]) * dir2[2]);
            const int at = !(top > dot) ? 3 : int(R(D(dot) + 0.5));
            if (at < 0) return false;
            F diff[3];
            for (int k = 0; k < 3; ++k) diff[k] = R(D(st[at][k]) - p[i][k]);
            const F fc = R(D(C[at]) * 0.125), fdd = R(D(Dt[at]) * 0.125);
            d2x = R(D(fc) * C[at] + d2x);
            for (int k = 0; k < 3; ++k) dx[k] = R(D(fc) * diff[k] + dx[k]);
            d2y = R(D(fdd) * Dt[at] + d2y);
            for (int k = 0; k < 3; ++k) dy[k] = R(D(fdd) * diff[k] + dy[k]);
        }
        if (d2x > 0) {
            const F f = R(-1.0 / d2x);
            for (int k = 0; k < 3; ++k) x[k] = R(D(f) * dx[k] + x[k]);
        }
        if (d2y > 0) {
            const F f = R(-1.0 / d2y);
            for (int k = 0; k < 3; ++k) y[k] = R(D(f) * dy[k] + y[k]);
        }
        bool done = true;
        for (int k = 0; k < 3; ++k) done &= D(dx[k]) * dx[k] < 0x1p-16 && D(dy[k]) * dy[k] < 0x1p-16;
        if (done) break;
    }
    return true;
}

// `w`, `winv`: D3DX's perceptual weights and their inverses.
inline bool EncodeColour(const Px px[16], const F w[3], const F winv[3], uint8_t out[8]) {
    F pts[16][3];
    for (int i = 0; i < 16; ++i)
        for (int k = 0; k < 3; ++k) {
            const F top = k == 1 ? 63.0f : 31.0f;
            const F q = R(D(int(R(D(px[i].v[k]) * top + 0.5))) * (k == 1 ? k63 : k31));
            pts[i][k] = R(D(q) * w[k]);
        }
    F x[3], y[3];
    if (!OptimizeRgb(pts, w, x, y)) return false;
    auto pack = [&](const F c[3]) {
        uint32_t v = 0;
        for (int k = 0; k < 3; ++k) {
            F t = R(D(winv[k]) * c[k]);
            t = t < 0 ? 0 : t > 1 ? 1 : t;
            v = v << (k == 1 ? 6 : 5) | uint32_t(int(R(D(t) * (k == 1 ? 63.0 : 31.0) + 0.5)));
        }
        return uint16_t(v);
    };
    const uint16_t wa = pack(x), wb = pack(y);
    if (wa == wb) {
        memcpy(out, &wa, 2), memcpy(out + 2, &wb, 2), memset(out + 4, 0, 4);
        return true;
    }
    F a[4], b[4];
    Rgb565(wa, a);
    Rgb565(wb, b);
    for (int k = 0; k < 3; ++k) a[k] = R(D(a[k]) * w[k]), b[k] = R(D(b[k]) * w[k]);
    // Four colours: the larger word first.
    const bool keep = wa > wb;
    const uint16_t c0 = keep ? wa : wb, c1 = keep ? wb : wa;
    const F *s0 = keep ? a : b, *s1 = keep ? b : a;
    memcpy(out, &c0, 2), memcpy(out + 2, &c1, 2);
    D d[3];
    for (int k = 0; k < 3; ++k) d[k] = D(s1[k]) - s0[k];
    F dir[3] = {R(d[0]), R(d[1]), R(d[2])};
    // (here the squared length stays in the x87 register: not rounded)
    const F scale = R(3.0 / (D(dir[1]) * dir[1] + D(dir[0]) * dir[0] + D(dir[2]) * dir[2]));
    for (int k = 0; k < 3; ++k) dir[k] = R(D(scale) * dir[k]);
    static const uint32_t map[4] = {0, 2, 3, 1};
    uint32_t bits = 0;
    for (int i = 0; i < 16; ++i) {
        F c[3];
        for (int k = 0; k < 3; ++k) c[k] = R(D(px[i].v[k]) * w[k]);
        const F dot = R((D(c[1]) - s0[1]) * dir[1] + (D(c[0]) - s0[0]) * dir[0] + (D(c[2]) - s0[2]) * dir[2]);
        const uint32_t at = !(dot > 0) ? 0 : !(3 > dot) ? 1 : map[int(R(D(dot) + 0.5))];
        bits = at << 30 | bits >> 2;
    }
    memcpy(out + 4, &bits, 4);
    return true;
}

// The next level of a w x h DXT5 level (power of two sides).
inline bool Level(const uint8_t* src, unsigned w, unsigned h, uint8_t* dst, const F weight[3], const F winv[3]) {
    const unsigned nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1, sbw = (w + 3) / 4, sbh = (h + 3) / 4;
    const unsigned bw = (nw + 3) / 4;
    std::atomic<bool> ok{true};
    ParallelRows((nh + 3) / 4, 4, [&](unsigned first, unsigned last) {
        Px in[2][2][16], px[16];
        for (unsigned by = first; by < last; ++by)
            for (unsigned bx = 0; bx < bw; ++bx) {
                for (unsigned j = 0; j < 2 && by * 2 + j < sbh; ++j)
                    for (unsigned i = 0; i < 2 && bx * 2 + i < sbw; ++i)
                        Decode(src + (size_t(by * 2 + j) * sbw + bx * 2 + i) * 16, in[j][i]);
                const unsigned cols = nw - bx * 4 < 4 ? nw - bx * 4 : 4, rows = nh - by * 4 < 4 ? nh - by * 4 : 4;
                for (unsigned y = 0; y < rows; ++y)
                    for (unsigned x = 0; x < cols; ++x) {
                        const unsigned x0 = 2 * x, x1 = w > 1 ? x0 + 1 : x0, y0 = 2 * y, y1 = h > 1 ? y0 + 1 : y0;
                        auto at = [&](unsigned sx, unsigned sy) -> const Px& { return in[sy / 4][sx / 4][sy % 4 * 4 + sx % 4]; };
                        const Px &a = at(x0, y0), &b = at(x1, y0), &c = at(x0, y1), &e = at(x1, y1);
                        for (int k = 0; k < 4; ++k) px[y * 4 + x].v[k] = (((a.v[k] + b.v[k]) + c.v[k]) + e.v[k]) * 0.25f;
                    }
                // A level under 4 pixels repeats itself to fill its block: {0,0,0,0}, {0,1,0,1}, {0,1,2,1}.
                static const unsigned pad[4] = {0, 0, 0, 1};
                for (unsigned y = 0; y < rows; ++y)
                    for (unsigned x = cols; x < 4; ++x) px[y * 4 + x] = px[y * 4 + pad[x]];
                for (unsigned y = rows; y < 4; ++y)
                    for (unsigned x = 0; x < 4; ++x) px[y * 4 + x] = px[pad[y] * 4 + x];
                uint8_t* out = dst + (size_t(by) * bw + bx) * 16;
                EncodeAlpha(px, out);
                if (!EncodeColour(px, weight, winv, out + 8)) ok = false;
            }
    });
    return ok;
}

// Appends levels 1.. of a w x h DXT5 image (both at least 4) to `out`. False: leave the file to D3DX.
inline bool Build(const uint8_t* level0, unsigned w, unsigned h, const F weight[3], const F winv[3], std::vector<uint8_t>& out) {
    size_t total = 0;
    for (unsigned a = w, b = h; a > 1 || b > 1;) {
        a = a > 1 ? a / 2 : 1, b = b > 1 ? b / 2 : 1;
        total += size_t((a + 3) / 4) * ((b + 3) / 4) * 16;
    }
    out.resize(total);
    const uint8_t* src = level0;
    uint8_t* dst = out.data();
    while (w > 1 || h > 1) {
        if (!Level(src, w, h, dst, weight, winv)) return false;
        w = w > 1 ? w / 2 : 1, h = h > 1 ? h / 2 : 1;
        src = dst;
        dst += size_t((w + 3) / 4) * ((h + 3) / 4) * 16;
    }
    return true;
}

}  // namespace dxt_mips

#ifdef __clang__
#pragma clang fp contract(on)
#endif
