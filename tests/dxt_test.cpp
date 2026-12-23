// The DXT decoder against the plain per-pixel one it replaced, over random blocks and odd sizes, with its speed.
//   g++ -O2 -std=c++17 tests/dxt_test.cpp -o /tmp/dxt_test && /tmp/dxt_test
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "../src/native/dxt.h"

namespace ref {
void Rgb565(uint16_t c, uint8_t out[4]) {
    out[2] = uint8_t(((c >> 11) & 31) * 255 / 31);
    out[1] = uint8_t(((c >> 5) & 63) * 255 / 63);
    out[0] = uint8_t((c & 31) * 255 / 31);
    out[3] = 255;
}

// Colour block (DXT1 semantics when `dxt1`, else always four colours) -> 16 BGRA pixels.
void DecodeColorBlock(const uint8_t* b, bool dxt1, uint8_t px[16][4]) {
    uint16_t c0 = uint16_t(b[0] | b[1] << 8), c1 = uint16_t(b[2] | b[3] << 8);
    uint8_t pal[4][4];
    Rgb565(c0, pal[0]);
    Rgb565(c1, pal[1]);
    if (c0 > c1 || !dxt1) {
        for (int k = 0; k < 4; ++k) {
            pal[2][k] = uint8_t((2 * pal[0][k] + pal[1][k] + 1) / 3);
            pal[3][k] = uint8_t((pal[0][k] + 2 * pal[1][k] + 1) / 3);
        }
    } else {
        for (int k = 0; k < 4; ++k) pal[2][k] = uint8_t((pal[0][k] + pal[1][k]) / 2);
        pal[3][0] = pal[3][1] = pal[3][2] = pal[3][3] = 0;  // transparent black
    }
    uint32_t idx = uint32_t(b[4] | b[5] << 8 | b[6] << 16 | uint32_t(b[7]) << 24);
    for (int i = 0; i < 16; ++i) memcpy(px[i], pal[(idx >> (2 * i)) & 3], 4);
}

void DecodeBlock(int f, const uint8_t* b, uint8_t px[16][4]) {
    if (f == 1) {
        DecodeColorBlock(b, true, px);
    } else if (f == 3) {
        DecodeColorBlock(b + 8, false, px);
        for (int i = 0; i < 16; ++i) px[i][3] = uint8_t(((b[i / 2] >> (4 * (i & 1))) & 15) * 17);
    } else {  // DXT4/5: interpolated alpha
        DecodeColorBlock(b + 8, false, px);
        uint8_t a[8] = {b[0], b[1]};
        if (a[0] > a[1]) {
            for (int i = 1; i < 7; ++i) a[i + 1] = uint8_t(((7 - i) * a[0] + i * a[1] + 3) / 7);
        } else {
            for (int i = 1; i < 5; ++i) a[i + 1] = uint8_t(((5 - i) * a[0] + i * a[1] + 2) / 5);
            a[6] = 0;
            a[7] = 255;
        }
        uint64_t bits = 0;
        for (int i = 0; i < 6; ++i) bits |= uint64_t(b[2 + i]) << (8 * i);
        for (int i = 0; i < 16; ++i) px[i][3] = a[(bits >> (3 * i)) & 7];
    }
}

// Guest DXT data (`rows` block rows of `pitch` bytes) -> host BGRA pixels of a w x h region.
void DecodeDxt(int f, const uint8_t* src, unsigned pitch, unsigned w, unsigned h, uint8_t* dst, int dst_pitch,
               int dst_format) {
    const bool packed16 = dst_format == 16;
    unsigned bw = (w + 3) / 4, bh = (h + 3) / 4, bytes = (f == 1 ? 8 : 16);
    uint8_t px[16][4];
    for (unsigned by = 0; by < bh; ++by) {
        for (unsigned bx = 0; bx < bw; ++bx) {
            DecodeBlock(f, src + by * pitch + bx * bytes, px);
            for (unsigned y = 0; y < 4 && by * 4 + y < h; ++y) {
                for (unsigned x = 0; x < 4 && bx * 4 + x < w; ++x) {
                    const uint8_t* p = px[y * 4 + x];
                    if (packed16) {  // B, G, R, A -> A1R5G5B5
                        uint16_t v = uint16_t((p[3] >= 128 ? 0x8000 : 0) | (p[2] >> 3) << 10 | (p[1] >> 3) << 5 |
                                              (p[0] >> 3));
                        memcpy(dst + int(by * 4 + y) * dst_pitch + (bx * 4 + x) * 2, &v, 2);
                    } else {
                        memcpy(dst + int(by * 4 + y) * dst_pitch + (bx * 4 + x) * 4, p, 4);
                    }
                }
            }
        }
    }
}

}  // namespace ref

static void Run(int kind, const uint8_t* s, unsigned pitch, unsigned w, unsigned h, uint8_t* d, int dp, bool p16) {
    const unsigned bh = (h + 3) / 4;
    if (kind == 1) dxt::Rows<1>(s, pitch, w, h, d, dp, p16, 0, bh);
    else if (kind == 3) dxt::Rows<3>(s, pitch, w, h, d, dp, p16, 0, bh);
    else dxt::Rows<5>(s, pitch, w, h, d, dp, p16, 0, bh);
}

int main() {
    std::mt19937 rng(1);
    int bad = 0;
    for (int n = 0; n < 20000; ++n) {
        const int kind = 1 + 2 * (n % 3);
        const bool p16 = n % 7 == 0;
        const unsigned w = 1 + rng() % 40, h = 1 + rng() % 40, pitch = (w + 3) / 4 * (kind == 1 ? 8 : 16);
        const int dp = int(w * (p16 ? 2 : 4) + 4 * (rng() % 3));
        std::vector<uint8_t> src(pitch * ((h + 3) / 4)), a(size_t(dp) * h, 0xcd), b = a;
        for (auto& x : src) x = uint8_t(rng());
        ref::DecodeDxt(kind, src.data(), pitch, w, h, a.data(), dp, p16 ? 16 : 0);
        Run(kind, src.data(), pitch, w, h, b.data(), dp, p16);
        bad += a != b;
    }
    printf("20000 random images, %d differ\n", bad);
    std::vector<uint8_t> src(1 << 20), dst(2048 * 2048 * 4);
    for (auto& x : src) x = uint8_t(rng());
    for (int kind : {1, 5}) {
        const unsigned side = kind == 1 ? 2048 : 1024, pitch = side / 4 * (kind == 1 ? 8 : 16);
        for (int which = 0; which < 2; ++which) {
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < 20; ++i)
                which ? Run(kind, src.data(), pitch, side, side, dst.data(), side * 4, false)
                      : ref::DecodeDxt(kind, src.data(), pitch, side, side, dst.data(), side * 4, 0);
            const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count();
            printf("DXT%d %s: %.2f ns/pixel\n", kind, which ? "new" : "old", ns / (20.0 * side * side));
        }
    }
    return bad != 0;
}
