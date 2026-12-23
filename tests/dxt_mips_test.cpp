// Mip levels made for DXT5 files (dxt_mips.h): packed blocks against the exact averages, over smooth and noisy images.
//   g++ -O2 -std=c++17 tests/dxt_mips_test.cpp -o /tmp/dxt_mips_test && /tmp/dxt_mips_test [FILE of dumped levels, see dxt_astc_test]
#include <cmath>
#include <chrono>
#include <cstdio>
#include <random>

#include "../src/native/dxt_mips.h"

double worst = 99, sum = 0; int count = 0; double ms = 0; size_t bytes = 0;
void Check(const std::vector<uint8_t>& lv0, unsigned w, unsigned h) {
    std::vector<uint8_t> out;
    auto t0 = std::chrono::steady_clock::now();
    dxt_mips::Build(lv0.data(), w, h, out);
    ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); bytes += lv0.size();
    size_t want = 0;
    for (unsigned a = w, b = h; a > 1 || b > 1;) { a = a > 1 ? a / 2 : 1, b = b > 1 ? b / 2 : 1; want += size_t((a + 3) / 4) * ((b + 3) / 4) * 16; }
    if (out.size() != want) { printf("size %zu, not %zu\n", out.size(), want); exit(1); }
    std::vector<uint32_t> top(size_t(w) * h), got(size_t(w / 2) * (h / 2));
    dxt::Rows<5>(lv0.data(), w * 4, w, h, (uint8_t*)top.data(), int(w * 4), false, 0, h / 4);
    dxt::Rows<5>(out.data(), (w / 2 + 3) / 4 * 16, w / 2, h / 2, (uint8_t*)got.data(), int(w * 2), false, 0, (h / 2 + 3) / 4);
    double se = 0;
    for (unsigned y = 0; y < h / 2; ++y) for (unsigned x = 0; x < w / 2; ++x) for (int s = 0; s < 32; s += 8) {
        const uint32_t* p = &top[size_t(y) * 2 * w + x * 2];
        double e = ((p[0] >> s & 255) + (p[1] >> s & 255) + (p[w] >> s & 255) + (p[w + 1] >> s & 255)) / 4. - (got[size_t(y) * (w / 2) + x] >> s & 255); se += e * e; }
    const double db = se ? 10 * log10(255 * 255 / (se / got.size() / 4)) : 99;
    if (db < worst) worst = db;
    sum += db; ++count;
}
int main(int argc, char** av) {
    if (argc > 1) {
        FILE* f = fopen(av[1], "rb"); uint32_t h[4];
        while (fread(h, 4, 4, f) == 4) { std::vector<uint8_t> b(size_t((h[1] + 3) / 4) * ((h[2] + 3) / 4) * (h[0] == 1 ? 8 : 16)); if (fread(b.data(), 1, b.size(), f) != b.size()) break; if (h[0] == 5) Check(b, h[1], h[2]); }
    } else {
        std::mt19937 r(1);
        for (unsigned w : {8u, 64u, 256u}) for (unsigned h : {8u, 32u, 256u}) {
            std::vector<uint32_t> img(size_t(w) * h); std::vector<uint8_t> b;
            for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x) { auto v = [&](double k) { return uint32_t(128 + 100 * sin(k * (x + 2 * y) / 40.) + r() % 12); }; img[y * w + x] = v(1) | v(1.1) << 8 | v(1.2) << 16 | v(2) << 24; }
            for (unsigned y = 0; y < h; y += 4) for (unsigned x = 0; x < w; x += 4) { uint32_t px[16]; for (unsigned i = 0; i < 16; ++i) px[i] = img[(y + i / 4) * w + x + i % 4]; b.resize(b.size() + 16); dxt_mips::Pack(px, &b[b.size() - 16]); }
            Check(b, w, h);
        }
        std::vector<uint8_t> flat(256, 0); Check(flat, 16, 16);
    }
    printf("%d images, level 1 against the exact average: mean %.1f dB, worst %.1f dB; %.0f ms for %.1f MiB\n", count, sum / count, worst, ms, bytes / 1048576.);
    return argc < 2 && worst < 30 ? puts("FAILED"), 1 : (puts("ok"), 0);
}
