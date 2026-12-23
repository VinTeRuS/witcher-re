// DXT1-5 blocks -> pixels as uint32 with memory order B, G, R, A (little-endian 0xAARRGGBB).
#pragma once
#include <cstdint>
#include <cstring>

namespace dxt {

// Colour block (DXT1 semantics when `dxt1`, else always four colours) -> palette of 4 pixels.
inline void Palette(const uint8_t* b, bool dxt1, uint32_t pal[4]) {
    const uint32_t c0 = uint32_t(b[0] | b[1] << 8), c1 = uint32_t(b[2] | b[3] << 8);
    const uint32_t r0 = (c0 >> 11) * 255 / 31, g0 = ((c0 >> 5) & 63) * 255 / 63, b0 = (c0 & 31) * 255 / 31;
    const uint32_t r1 = (c1 >> 11) * 255 / 31, g1 = ((c1 >> 5) & 63) * 255 / 63, b1 = (c1 & 31) * 255 / 31;
    auto px = [](uint32_t r, uint32_t g, uint32_t b) { return 0xff000000u | r << 16 | g << 8 | b; };
    pal[0] = px(r0, g0, b0);
    pal[1] = px(r1, g1, b1);
    if (c0 > c1 || !dxt1) {
        pal[2] = px((2 * r0 + r1 + 1) / 3, (2 * g0 + g1 + 1) / 3, (2 * b0 + b1 + 1) / 3);
        pal[3] = px((r0 + 2 * r1 + 1) / 3, (g0 + 2 * g1 + 1) / 3, (b0 + 2 * b1 + 1) / 3);
    } else {
        pal[2] = px((r0 + r1) / 2, (g0 + g1) / 2, (b0 + b1) / 2);
        pal[3] = 0;  // transparent black
    }
}

// One block -> 16 pixels. `kind`: 1, 3 (DXT2/3) or 5 (DXT4/5).
template <int kind>
inline void Block(const uint8_t* b, uint32_t px[16]) {
    const uint8_t* c = kind == 1 ? b : b + 8;
    uint32_t pal[4];
    Palette(c, kind == 1, pal);
    uint32_t idx;
    memcpy(&idx, c + 4, 4);
    for (int i = 0; i < 16; ++i) px[i] = pal[(idx >> (2 * i)) & 3];
    if (kind == 1) return;
    uint64_t bits;
    memcpy(&bits, b, 8);
    if (kind == 3) {
        for (int i = 0; i < 16; ++i) px[i] = (px[i] & 0xffffffu) | uint32_t((bits >> (4 * i)) & 15) * 17 << 24;
        return;
    }
    const uint32_t a0 = b[0], a1 = b[1];
    uint32_t a[8] = {a0 << 24, a1 << 24};
    if (a0 > a1) {
        for (uint32_t i = 1; i < 7; ++i) a[i + 1] = (((7 - i) * a0 + i * a1 + 3) / 7) << 24;
    } else {
        for (uint32_t i = 1; i < 5; ++i) a[i + 1] = (((5 - i) * a0 + i * a1 + 2) / 5) << 24;
        a[6] = 0;
        a[7] = 0xff000000u;
    }
    bits >>= 16;
    for (int i = 0; i < 16; ++i) px[i] = (px[i] & 0xffffffu) | a[(bits >> (3 * i)) & 7];
}

// Block rows [first, last) of a w x h region. `packed16`: A1R5G5B5 instead of 8888.
template <int kind>
void Rows(const uint8_t* src, unsigned pitch, unsigned w, unsigned h, uint8_t* dst, int dst_pitch, bool packed16,
          unsigned first, unsigned last) {
    constexpr unsigned bytes = kind == 1 ? 8 : 16;
    for (unsigned by = first; by < last; ++by) {
        const uint8_t* s = src + by * pitch;
        uint8_t* d = dst + int(by * 4) * dst_pitch;
        const unsigned rows = h - by * 4 < 4 ? h - by * 4 : 4;
        for (unsigned x0 = 0; x0 < w; x0 += 4, s += bytes) {
            uint32_t px[16];
            Block<kind>(s, px);
            const unsigned cols = w - x0 < 4 ? w - x0 : 4;
            for (unsigned y = 0; y < rows; ++y) {
                uint8_t* out = d + int(y) * dst_pitch;
                if (!packed16) {
                    if (cols == 4)
                        memcpy(out + x0 * 4, px + y * 4, 16);
                    else
                        memcpy(out + x0 * 4, px + y * 4, cols * 4);
                    continue;
                }
                for (unsigned x = 0; x < cols; ++x) {
                    const uint32_t p = px[y * 4 + x];
                    const uint16_t v = uint16_t((p >> 31) << 15 | ((p >> 19) & 31) << 10 | ((p >> 11) & 31) << 5 |
                                                ((p >> 3) & 31));
                    memcpy(out + (x0 + x) * 2, &v, 2);
                }
            }
        }
    }
}

}  // namespace dxt
