// The mip levels a DXT5 file lacks, for GPUs without BC (dxt_mips.h builds them exactly as D3DX): 2x2 averages of the
// decoded level above, packed to DXT5 again with a quicker encoder.
#pragma once
#include <vector>

#include "dxt.h"
#include "parallel.h"

namespace dxt_mips_fast {

// 16 pixels (B, G, R, A bytes) -> a DXT5 block. Colour: the ends of the principal axis, then one least squares pass.
inline void Pack(const uint32_t px[16], uint8_t out[16]) {
    int v[16][4], lo = 255, hi = 0;
    float mean[3] = {};
    for (int i = 0; i < 16; ++i) {
        for (int k = 0; k < 4; ++k) v[i][k] = int(px[i] >> (8 * k) & 255);
        for (int k = 0; k < 3; ++k) mean[k] += float(v[i][k]) / 16;
        if (v[i][3] < lo) lo = v[i][3];
        if (v[i][3] > hi) hi = v[i][3];
    }
    uint64_t bits = 0;  // hi > lo: eight steps, 0 = hi, 1 = lo, 2..7 between; equal: index 0
    for (int i = 0; i < 16 && hi > lo; ++i) {
        const int s = ((hi - v[i][3]) * 14 + (hi - lo)) / (2 * (hi - lo));  // 0..7 from hi to lo
        bits |= uint64_t(s == 0 ? 0 : s == 7 ? 1 : s + 1) << (3 * i);
    }
    out[0] = uint8_t(hi), out[1] = uint8_t(lo);
    memcpy(out + 2, &bits, 6);

    float cov[6] = {}, axis[3] = {1, 1, 1};
    for (auto& p : v) {
        const float d[3] = {float(p[0]) - mean[0], float(p[1]) - mean[1], float(p[2]) - mean[2]};
        cov[0] += d[0] * d[0], cov[1] += d[0] * d[1], cov[2] += d[0] * d[2], cov[3] += d[1] * d[1], cov[4] += d[1] * d[2], cov[5] += d[2] * d[2];
    }
    for (int it = 0; it < 6; ++it) {
        const float a = cov[0] * axis[0] + cov[1] * axis[1] + cov[2] * axis[2], b = cov[1] * axis[0] + cov[3] * axis[1] + cov[4] * axis[2],
                    c = cov[2] * axis[0] + cov[4] * axis[1] + cov[5] * axis[2];
        const float m = (a < 0 ? -a : a) + (b < 0 ? -b : b) + (c < 0 ? -c : c);
        if (m < 1e-3f) break;
        axis[0] = a / m, axis[1] = b / m, axis[2] = c / m;
    }
    const float len = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
    float tmin = 0, tmax = 0;
    for (auto& p : v) {
        const float t = ((float(p[0]) - mean[0]) * axis[0] + (float(p[1]) - mean[1]) * axis[1] + (float(p[2]) - mean[2]) * axis[2]) / len;
        if (t < tmin) tmin = t;
        if (t > tmax) tmax = t;
    }
    float e[2][3];
    for (int k = 0; k < 3; ++k) e[0][k] = mean[k] + tmax * axis[k], e[1][k] = mean[k] + tmin * axis[k];

    long best = -1;
    for (int pass = 0; pass < 2; ++pass) {
        uint32_t c[2];
        for (int j = 0; j < 2; ++j) {
            auto q = [&](int k, int top) {
                const float x = e[j][k] < 0 ? 0 : e[j][k] > 255 ? 255 : e[j][k];
                return uint32_t(x * float(top) / 255 + 0.5f);
            };
            c[j] = q(2, 31) << 11 | q(1, 63) << 5 | q(0, 31);
        }
        const uint8_t head[4] = {uint8_t(c[0]), uint8_t(c[0] >> 8), uint8_t(c[1]), uint8_t(c[1] >> 8)};
        uint32_t pal[4], idx = 0;
        dxt::Palette(head, false, pal);
        long err = 0;
        for (int i = 0; i < 16; ++i) {
            long near = -1;
            uint32_t at = 0;
            for (uint32_t j = 0; j < 4; ++j) {
                long d = 0;
                for (int k = 0; k < 3; ++k) { const int x = v[i][k] - int(pal[j] >> (8 * k) & 255); d += x * x; }
                if (near < 0 || d < near) near = d, at = j;
            }
            err += near;
            idx |= at << (2 * i);
        }
        if (best >= 0 && err >= best) break;
        best = err;
        memcpy(out + 8, head, 4);
        memcpy(out + 12, &idx, 4);
        if (pass) break;
        // Endpoints that fit these indices best.
        static const float kW[4] = {1, 0, 2.f / 3, 1.f / 3};
        float aa = 0, ab = 0, bb = 0, ax[3] = {}, bx[3] = {};
        for (int i = 0; i < 16; ++i) {
            const float a = kW[idx >> (2 * i) & 3], b = 1 - a;
            aa += a * a, ab += a * b, bb += b * b;
            for (int k = 0; k < 3; ++k) ax[k] += a * float(v[i][k]), bx[k] += b * float(v[i][k]);
        }
        const float det = aa * bb - ab * ab;
        if (det < 1e-3f) break;
        for (int k = 0; k < 3; ++k) e[0][k] = (ax[k] * bb - bx[k] * ab) / det, e[1][k] = (bx[k] * aa - ax[k] * ab) / det;
    }
}

// Appends levels 1.. of a w x h DXT5 image (both at least 4) to `out`.
inline void Build(const uint8_t* level0, unsigned w, unsigned h, std::vector<uint8_t>& out) {
    std::vector<uint32_t> cur(size_t(w) * h), next;
    ParallelRows(h / 4, 16, [&](unsigned a, unsigned b) { dxt::Rows<5>(level0, w * 4, w, h, reinterpret_cast<uint8_t*>(cur.data()), int(w * 4), false, a, b); });
    while (w > 1 || h > 1) {
        const unsigned nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1, dx = w > 1, dy = h > 1;
        const unsigned blocks = (nw + 3) / 4;
        const size_t at = out.size();
        out.resize(at + size_t(blocks) * ((nh + 3) / 4) * 16);
        next.resize(size_t(nw) * nh);
        ParallelRows(nh, 64, [&](unsigned a, unsigned b) {
            for (unsigned y = a; y < b; ++y)
              for (unsigned x = 0; x < nw; ++x) {
                const uint32_t *r0 = &cur[size_t(y) * (1 + dy) * w + x * (1 + dx)], *r1 = r0 + dy * w;
                uint32_t p = 0;
                for (int s = 0; s < 32; s += 8) p |= ((r0[0] >> s & 255) + (r0[dx] >> s & 255) + (r1[0] >> s & 255) + (r1[dx] >> s & 255) + 2) / 4 << s;
                next[size_t(y) * nw + x] = p;
            }
        });
        cur.swap(next);
        w = nw, h = nh;
        ParallelRows((h + 3) / 4, 16, [&](unsigned a, unsigned b) {
          for (unsigned y = a * 4; y < b * 4; y += 4)
            for (unsigned x = 0; x < w; x += 4) {
                uint32_t px[16];  // a level under 4 pixels repeats itself to fill its block
                for (unsigned i = 0; i < 16; ++i) px[i] = cur[size_t((y + i / 4) % h) * w + (x + i % 4) % w];
                Pack(px, &out[at + (size_t(y / 4) * blocks + x / 4) * 16]);
            }
        });
    }
}

}  // namespace dxt_mips_fast
