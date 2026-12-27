// The gamepad's d-pad in the game's menus: from the cursor to the next thing that can be clicked, in one direction. The
// widgets are 3D models with no rectangles to read, so the game's own hit test (witcher.exe 0x9bb3d0, the one behind
// hovering) is asked about points in order of closeness: what it names is there, visible and on top. On the game's main
// thread, a few milliseconds at a time; nothing of the game changes (the two fields the test caches in are put back).
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

#include "guest.h"

namespace native {

namespace {

constexpr uint32_t kGuiMan = 0x00ee47b4;  // CGuiMan*: +0x64 last hit, +0xa0/+0xa4 its screen size, +0xf0 hit depth
constexpr uint32_t kPick = 0x009bb3d0;    // control* thiscall(x, y from the bottom, 0)
constexpr uint32_t kScrollArrow = 0x00bd9538;  // vtable of a scroll bar's end buttons, which have no parts
constexpr int kSlice = 10000, kRest = 6;   // us of picks in one go, ms between two goes

std::mutex g_mutex;      // the two below; never held across game code
uint64_t g_request = 0;  // 1<<63 | dir<<32 | y<<16 | x, GUI pixels from the bottom
int64_t g_answer = kNavPending;

struct Point {
    int16_t a, s;  // along the direction and to its side
    int cost;
};

const std::vector<Point>& Points() {  // nearest first; the side counts four times
    static const std::vector<Point> points = [] {
        std::vector<Point> v;
        for (int a = 8; a <= 1400; a += 14)  // the smallest targets are about 16 across
            for (int s = -704; s <= 704; s += 16) {
                const int cost = a + std::abs(s) * 4;
                if (std::abs(s) <= a + 100 && cost <= 1400) v.push_back({int16_t(a), int16_t(s), cost});
            }
        std::sort(v.begin(), v.end(), [](const Point& l, const Point& r) { return l.cost < r.cost; });
        return v;
    }();
    return points;
}

uint32_t Pick(uint32_t man, int x, int y) {
    const uint32_t hit = R32(man + 0x64), depth = R32(man + 0xf0);
    W32(man + 0x64, 0);
    const uint32_t c = GuestCall(kPick, {uint32_t(x), uint32_t(y), 0}, man);
    W32(man + 0x64, hit);
    W32(man + 0xf0, depth);
    return c;
}

bool Pointer(uint32_t p) { return p >= 0x10000 && !(p & 3); }

// A widget's model has named parts (std::vector at +0x2c of {?, std::string}, 0x1c bytes each). Buttons, list rows, tabs,
// slots and checkboxes have a highlight or an empty "Dummy" to hit; panels, pictures and labels do not.
// shortcut: a slider (0x00bd9690) is one control, arrows and all, so it is left to the stick; split it if asked for.
bool Clickable(uint32_t c) {
    if (R32(c) == kScrollArrow) return true;
    const uint32_t begin = R32(c + 0x2c), end = R32(c + 0x30);
    if (!Pointer(begin) || end <= begin || end - begin > 0x1c * 32 || (end - begin) % 0x1c) return false;
    for (uint32_t p = begin; p < end; p += 0x1c) {
        const std::string name(reinterpret_cast<const char*>(G(p + 8)), 8);  // short names are kept inside
        for (const char* n : {"Dummy", "Hilight", "Clicked"})
            if (name.compare(0, std::string::traits_type::length(n), n) == 0) return true;
    }
    return false;
}

// The game's own rule for hovering (0x9b9cf0): with a window on top (the stack at +0x70), only what is in it; a
// control may stand in for another (+0x24). +0x18: the parent.
bool Reachable(uint32_t man, uint32_t c) {
    const uint32_t n = R32(man + 0x74), stack = R32(man + 0x70);
    if (!n || n > 256 || !Pointer(stack)) return true;
    const uint32_t top = R32(stack + 4 * (n - 1));
    if (!Pointer(top)) return true;
    if (Pointer(R32(c + 0x24))) c = R32(c + 0x24);
    for (int depth = 0; Pointer(c) && depth < 32; ++depth, c = R32(c + 0x18))
        if (c == top) return true;
    return false;
}

struct Search {
    uint64_t request = 0;
    size_t next = 0;
    uint32_t here = 0;  // under the cursor
    std::vector<uint32_t> passed;
} g_search;

}  // namespace

void GuiNavRequest(int x, int y, int dir) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_answer = kNavPending;
    g_request = 1ull << 63 | uint64_t(dir & 3) << 32 | uint64_t(uint16_t(y)) << 16 | uint16_t(x);
}

int64_t GuiNavAnswer() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_answer;
}

void GuiNavPump(bool cursor_view) {
    std::unique_lock<std::mutex> lock(g_mutex);
    const uint64_t request = g_request;
    lock.unlock();
    if (!request) return;
    const auto answer = [&](int64_t a) {
        g_search.request = 0;
        std::lock_guard<std::mutex> publish(g_mutex);
        if (g_request == request) g_request = 0, g_answer = a;  // else asked anew meanwhile
    };
    const uint32_t man = R32(kGuiMan);
    const int w = Pointer(man) ? int(R32(man + 0xa0)) : 0, h = Pointer(man) ? int(R32(man + 0xa4)) : 0;
    if (!cursor_view || w < 320 || w > 16384 || h < 200 || h > 16384) return answer(kNavStep);
    static std::chrono::steady_clock::time_point last;
    const auto start = std::chrono::steady_clock::now();
    if (start - last < std::chrono::milliseconds(kRest)) return;
    const int x = int(request & 0xffff), y = int(request >> 16 & 0xffff), dir = int(request >> 32 & 3);
    const int dx = dir == 0 ? -1 : dir == 1 ? 1 : 0, dy = dir == 2 ? 1 : dir == 3 ? -1 : 0;  // y from the bottom
    if (g_search.request != request) {
        g_search = {request, 0, Pick(man, x, y), {}};
        if (g_search.here && !(Clickable(g_search.here) && Reachable(man, g_search.here))) g_search.here = 0;
    }
    const auto& points = Points();
    const auto spent = [&] { return std::chrono::steady_clock::now() - start > std::chrono::microseconds(kSlice); };
    while (g_search.next < points.size() && !spent()) {
        const Point p = points[g_search.next++];
        const int px = x + dx * p.a - dy * p.s, py = y + dy * p.a + dx * p.s;
        if (px < 0 || px >= w || py < 0 || py >= h) continue;
        const uint32_t c = Pick(man, px, py);
        auto& passed = g_search.passed;
        if (!c || c == g_search.here || std::find(passed.begin(), passed.end(), c) != passed.end()) continue;
        passed.push_back(c);
        if (!Clickable(c) || !Reachable(man, c)) continue;
        // its extent from the point found, then its middle
        const auto reach = [&](int sx, int sy) {
            int n = 0;
            while (n < 160 && Pick(man, px + sx * (n + 6), py + sy * (n + 6)) == c) n += 6;
            return n;
        };
        const int left = px - reach(-1, 0), right = px + reach(1, 0), low = py - reach(0, -1), high = py + reach(0, 1);
        int cx = (left + right) / 2, cy = (low + high) / 2;
        if (Pick(man, cx, cy) != c) cx = px, cy = py;
        // that way for real, not a neighbour across the direction that only reaches into it
        const int along = (cx - x) * dx + (cy - y) * dy;
        const int off = dx ? std::max({0, low - y, y - high}) : std::max({0, left - x, x - right});
        if (along <= 6 || off > 2 * along + 40) continue;
        return answer(int64_t(cy) << 16 | cx);
    }
    last = std::chrono::steady_clock::now();
    if (g_search.next >= points.size()) answer(g_search.here ? kNavStay : kNavStep);
}

}  // namespace native
