// Natively run or merged pieces of the engine's scene code (GATE_HOOKS in tools/recomp/game.py).
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "guest.h"
#include "runtime_fp.h"

using namespace native;

extern "C" {
void f_0059c880(Ctx* c);
void f_0059d560(Ctx* c);
void f_00455490(Ctx* c);
void f_0054ff90(Ctx* c);
void f_0044f750(Ctx* c);
void f_0054b150(Ctx* c);
void f_0059d6a0(Ctx* c);
void f_005bfa80(Ctx* c);
void f_005bfb70(Ctx* c);
void f_005bfc60(Ctx* c);
void f_005bfd50(Ctx* c);
void f_005c0cf0(Ctx* c);
void f_00763550(Ctx* c);
void f_005970b0(Ctx* c);
void f_007b02c0(Ctx* c);
void f_00765cf0(Ctx* c);
void f_008492e0(Ctx* c);
void f_102316b1(Ctx* c);  // d3dx9_35
void f_1034aa7c(Ctx* c);
}

namespace {
thread_local uint32_t t_outer = 0;    // esp of the outermost add/remove of an object's parts, 0 = none
thread_local uint32_t t_relight = 0;  // the area whose lights are to be found again after it

const char* Text(uint32_t s) {  // the engine's string (strcmp.cpp)
    const uint32_t capacity = R32(s + 4);
    const uint32_t p = !capacity ? 0 : capacity <= 16 ? s + 8 : R32(s);
    return p ? Ptr<char>(p) : "";
}

// The nodes of the area's tree that hold lights, in the engine's walking order, and the part of them under each node.
// Valid during f_0059c880, which changes neither the tree nor the lights.
std::atomic<uintptr_t> g_walker{0};  // ThreadSelf() of the thread inside that call, asked at every node of every walk
thread_local std::vector<uint32_t> t_lit;
thread_local std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> t_under;

void Collect(uint32_t node, std::vector<uint32_t>& lit, std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>>& under) {
    if (!node) return;
    const uint8_t flags = R8(node + 0x5c);
    if ((flags & 1) && !(flags & 2)) return;  // the walk stops at these; they are not in t_under
    const uint32_t first = uint32_t(lit.size());
    if (int32_t(R32(R32(node + 0x60) + 4)) > 0) lit.push_back(node);
    Collect(R32(node + 0x10), lit, under);
    Collect(R32(node + 0x14), lit, under);
    under[node] = {first, uint32_t(lit.size())};
}

int Parts(Ctx* c, void (*fn)(Ctx*)) {
    if (t_outer && c->esp <= t_outer) return 0;  // fn below, or a child part
    t_outer = c->esp, t_relight = 0;
    fn(c);
    t_outer = 0;
    if (const uint32_t area = t_relight) {
        const uint32_t eax = c->eax, ecx = c->ecx, edx = c->edx;
        c->esp -= 4;  // its return address
        W32(c->esp, 0);
        c->ecx = area;
        f_0059c880(c);
        c->eax = eax, c->ecx = ecx, c->edx = edx;
    }
    return 1;
}
}  // namespace

// An object's parts enter (f_0059d560) or leave (f_0059d6a0) an area, part by part, and every light among them made the
// engine find the lights of everything in the area anew (f_0059c880): up to a second's hitch for an object with several.
// Only the last result is ever used, so it is done once, after the last part.
extern "C" int GateAddParts(Ctx* c) { return Parts(c, f_0059d560); }
extern "C" int GateRemoveParts(Ctx* c) { return Parts(c, f_0059d6a0); }
extern "C" int GateRelight(Ctx* c) {
    if (t_outer && c->esp < t_outer && (!t_relight || t_relight == c->ecx)) {
        t_relight = c->ecx;
        c->esp += 4;
        return 1;
    }
    if (g_walker.load(std::memory_order_relaxed) == ThreadSelf()) return 0;  // the call below
    t_lit.clear(), t_under.clear();
    Collect(R32(c->ecx + 0x1b4), t_lit, t_under);
    g_walker.store(ThreadSelf(), std::memory_order_relaxed);
    f_0059c880(c);
    g_walker.store(0, std::memory_order_relaxed);
    return 1;
}

// walk(node, fn, argument). For everything in the area f_0059c880 walks the nodes around it with one of four functions
// that do nothing at a node without lights, which is nearly all of them.
extern "C" int GateTreeWalk(Ctx* c) {
    if (g_walker.load(std::memory_order_relaxed) != ThreadSelf()) return 0;
    void (*fn)(Ctx*);
    switch (R32(c->esp + 8)) {
        case 0x5bfa80: fn = f_005bfa80; break;
        case 0x5bfb70: fn = f_005bfb70; break;
        case 0x5bfc60: fn = f_005bfc60; break;
        case 0x5bfd50: fn = f_005bfd50; break;
        default: return 0;
    }
    const auto it = t_under.find(R32(c->esp + 4));
    if (it == t_under.end()) return 0;
    const uint32_t esp = c->esp, argument = R32(esp + 12);
    for (uint32_t i = it->second.first; i < it->second.second; ++i) {
        c->esp = esp - 12;
        W32(esp - 4, argument);
        W32(esp - 8, t_lit[i]);
        W32(esp - 12, 0);  // the return address
        fn(c);
    }
    c->esp = esp + 4;
    return 1;
}

// find(first, last, key) over the engine's strings, 24 bytes each. Its only caller (f_009e4520) collects the animation
// names of a character in a list without duplicates: the list is the same as at the last call or one name longer, so an
// index of it is kept; any other list is indexed anew.
extern "C" int GateFindString(Ctx* c) {
    static thread_local std::unordered_map<std::string_view, uint32_t> index;  // text (in guest memory) -> position
    static thread_local uint32_t list = 0, known = 0;
    const uint32_t first = R32(c->esp + 4), count = (R32(c->esp + 8) - first) / 24;
    if (first != list || count < known || count > known + 1) index.clear(), known = 0, list = first;
    for (; known < count; ++known) index.emplace(Text(first + known * 24), known);  // keeps the first of equal ones
    const auto it = index.find(Text(R32(c->esp + 12)));
    c->eax = first + (it == index.end() ? count : it->second) * 24;
    c->esp += 4;
    return 1;
}

// thiscall remove(&value) of the engine's arrays {uint32_t* data; int count; ...}: drops the last one equal to it.
extern "C" int GateArrayRemove(Ctx* c) {
    const int last = int(R32(c->ecx + 4)) - 1;
    const uint32_t value = R32(R32(c->esp + 4));
    uint32_t* data = Ptr<uint32_t>(R32(c->ecx));
    int i = last;
    while (i >= 0 && data[i] != value) --i;
    if (i >= 0) {
        W32(c->ecx + 4, uint32_t(last));
        memmove(data + i, data + i + 1, size_t(last - i) * 4);
    }
    c->eax = i >= 0 ? uint32_t(last) : 0xffffffffu;
    c->esp += 8;
    return 1;
}

namespace {
const bool g_math_check = getenv("WITCHERRE_MATH_CHECK") != nullptr;
thread_local bool t_original[12];  // checking: the call underneath is the original's (what it calls is checked too)
uint64_t g_checked[12], g_differ[12];

void Count(int which, bool differs) {
    static const char* const kNames[12] = {"rotate", "box", "node", "walkmesh", "utf8", "visible list", "matrix", "parameter", "owner sphere", "name search", "has name", "find node"};
    g_differ[which] += differs;
    const uint64_t n = ++g_checked[which];
    if ((n & (n - 1)) == 0 || n % 100000 == 0 || differs)  // 1, 2, 4, ...: the rare ones show too
        Log("math check: %s %llu/%llu differ", kNames[which], (unsigned long long)g_differ[which], (unsigned long long)n);
}

}  // namespace

namespace {
struct SameName {  // _stricmp(s, want) == 0; most entries already differ in the first letter
    const char* want;
    int initial;
    explicit SameName(uint32_t a) : want(Str(a)), initial(uint8_t(want[0])) {}
    bool operator()(uint32_t s) const {
        const int first = uint8_t(*Str(s)), d = first ^ initial;
        if (d && d != 0x20 && (first | initial) < 0x80) return false;  // two ASCII letters that no case rule joins
        return !strcasecmp(Str(s), want);
    }
};
}  // namespace

// The two name searches of the animation lookup (f_005310a0, f_00530ec0): the first entry of the object's list whose
// name matches, ignoring case. Starting a dialogue makes ~24M _stricmp calls through the import table there. The loops
// are patched out of the image (BYTE_PATCHES) to a call of the padding stub at 00531394, which this replaces.
extern "C" int GateFindByName(Ctx* c) {
    const uint32_t esp = c->esp;
    const bool first_site = R32(esp) == 0x005310edu;  // else 00530ef9
    const uint32_t obj = first_site ? c->ebx : c->edi;
    const uint32_t name = first_site ? R32(esp + 4 + 0x24) : c->ebx;
    const uint32_t out = first_site ? R32(esp + 4 + 0x28) : c->ebp;
    const uint32_t list = R32(obj + 0x98), items = R32(list);
    const int32_t n = int32_t(R32(list + 4));  // > 0, the caller tested it
    const SameName same(name);
    int32_t i = 0;
    while (i < n && !same(R32(items + 4 * i) + 1)) i++;
    if (g_math_check) {  // the original loop: the import, one entry after another
        int32_t j = 0;
        for (; j < n; j++) {
            W32(c->esp -= 4, name);
            W32(c->esp -= 4, R32(items + 4 * j) + 1);
            W32(c->esp -= 4, 0x00531394u);
            RecompDispatch(c, R32(0x00b3f7b0u));
            c->esp += 8;
            if (!c->eax) break;
        }
        Count(9, i != j);
    }
    if (i < n) W32(out, R32(items + 4 * i) + 0x44);
    c->esp = esp + 4;
    return 1;
}

namespace {
// f_0054b150: the first node of the tree, parents before children, with this name.
uint32_t FindNode(uint32_t node, uint32_t name, const SameName& same) {
    if (!node) return 0;
    if (same(R32(node + 0x50) + 0x20)) return node;
    for (int32_t i = 0; i < int32_t(R32(node + 0xd4)); i++)
        if (uint32_t found = FindNode(R32(R32(node + 0xd0) + 4 * i), name, same)) return found;
    return 0;
}
}  // namespace

// f_0044f750 (thiscall): is the object's name (this + 4) in the vector of strings? Asked 30k times a frame.
extern "C" int GateHasName(Ctx* c) {
    if (t_original[10]) return 0;
    const uint32_t vec = R32(c->esp + 4), begin = R32(vec + 4);
    const uint32_t n = begin ? uint32_t(int32_t(R32(vec + 8) - begin) >> 2) : 0;
    const SameName same(c->ecx + 4);
    uint32_t i = 0;
    while (i < n && !same(R32(begin + 4 * i))) i++;
    const uint32_t eax = i < n ? 1 : n & ~0xffu;  // al is the answer, the rest is what the loop leaves
    if (g_math_check) {
        t_original[10] = true;
        f_0044f750(c);
        t_original[10] = false;
        Count(10, c->eax != eax);
        return 1;
    }
    c->eax = eax;
    c->esp += 8;
    return 1;
}

extern "C" int GateFindNode(Ctx* c) {
    if (t_original[11]) return 0;
    const uint32_t node = R32(c->esp + 4), name = R32(c->esp + 8);
    const uint32_t found = node && name ? FindNode(node, name, SameName(name)) : 0;
    if (g_math_check) {
        t_original[11] = true;
        f_0054b150(c);
        t_original[11] = false;
        Count(11, c->eax != found);
        return 1;
    }
    c->eax = found;
    c->esp += 4;
    return 1;
}

// The visibility pass for one node of the area's tree (f_005c0cf0: node, area, view planes). Most of its time went into
// one list of the node's objects, each of them far away in memory, that are then found to be outside the view. They are
// fetched together and tested here (the pass's own test); it gets the list without those it would skip.
#pragma STDC FP_CONTRACT OFF
extern "C" int GateVisibleNode(Ctx* c) {
    static std::atomic<uint32_t> g_real{0};  // a guest esp: each thread's is in its own stack
    const uint32_t esp = c->esp;
    if (esp == g_real.load(std::memory_order_relaxed)) {  // the call below
        g_real.store(0, std::memory_order_relaxed);
        return 0;
    }
    const uint32_t node = R32(esp + 4), planes = R32(esp + 12), leaf = node ? R32(node + 0x60) : 0;
    const int count = leaf ? int(R32(leaf + 0x64)) : 0;
    constexpr int kMax = 8192;
    if (count <= 0 || count > kMax) return 0;
    const uint32_t list = R32(leaf + 0x60);
    auto fetch = [&](int i) {
        const char* object = Ptr<char>(R32(list + 4 * uint32_t(i)));
        for (int at : {0, 0x148}) __builtin_prefetch(object + at);
    };
    constexpr int kAhead = 12;
    for (int i = 0; i < count && i < kAhead; ++i) fetch(i);
    const float* plane = Ptr<float>(R32(planes));
    const int plane_count = int(R32(planes + 4));
    const uint32_t below = esp - 4 * uint32_t(count) - 16;  // on the guest's stack, where the pass gets it
    int kept = 0;
    for (int i = 0; i < count; ++i) {
        if (i + kAhead < count) fetch(i + kAhead);
        const uint32_t object = R32(list + 4 * uint32_t(i));
        bool outside = false;
        if (R32(R32(object) + 0xd0) == 0x5b7b90) {  // "always visible": this one is `return false`
            const float* box = Ptr<float>(object + 0x140);  // the largest corner, then the smallest
            for (int k = 0; k < plane_count && !outside; ++k) {
                const float* p = plane + 4 * k;
                const float x = p[0] > 0 ? box[0] : box[3], y = p[1] > 0 ? box[1] : box[4], z = p[2] > 0 ? box[2] : box[5];
                outside = p[0] * x + p[1] * y + p[2] * z + p[3] > 0;
            }
        }
        if (!outside) W32(below + 4 * uint32_t(kept++), object);
    }
    if (kept == count) return 0;
    const uint32_t frame = below - 16;
    for (uint32_t k = 0; k < 16; k += 4) W32(frame + k, R32(esp + k));
    W32(leaf + 0x60, below);
    W32(leaf + 0x64, uint32_t(kept));
    g_real.store(frame, std::memory_order_relaxed);
    c->esp = frame;
    std::vector<uint32_t> given;
    if (g_math_check) given.assign(Ptr<uint32_t>(below), Ptr<uint32_t>(below) + kept);
    f_005c0cf0(c);
    if (g_math_check) {  // the pass got every object it would not skip, in order, and the list stayed as it was
        int at = 0;
        bool differs = memcmp(given.data(), Ptr<uint32_t>(below), 4 * size_t(kept)) != 0;
        for (int i = 0; i < count; ++i) {
            const uint32_t object = R32(list + 4 * uint32_t(i));
            if (at < kept && given[at] == object) ++at;
        }
        Count(5, differs || at != kept);
    }
    W32(leaf + 0x60, list);
    W32(leaf + 0x64, uint32_t(count));
    c->esp = esp + 4;
    return 1;
}

// Three small functions of the engine that relighting, adding objects and drawing go through millions of times, in
// native code with the original's order of operations. WITCHERRE_MATH_CHECK=1 runs both and counts differences.
namespace {
// f_00763550: v turned by the quaternion q. `out` may be `v`: it is written and read in the original's order.
void Rotate(const float* q, const float* v, float* out) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float xy = x * y, yy = y * y, xz = x * z, xw = x * w, zy = z * y, wy = w * y, ww = w * w, wz = w * z, zz = z * z;
    const float m00 = 1.0f - (ww + zz) * 2.0f, m02 = (xz + wy) * 2.0f, m01 = (zy - xw) * 2.0f;
    const float first = m00 * v[0] + m02 * v[2];
    const float v1 = v[1];
    out[0] = first + m01 * v1;
    const float v2 = v[2];
    const float second = (1.0f - (ww + yy) * 2.0f) * v1 + (wz - xy) * 2.0f * v2;
    const float v0 = v[0];
    out[1] = second + (xw + zy) * 2.0f * v0;
    const float third = (1.0f - (zz + yy) * 2.0f) * v2 + (wz + xy) * 2.0f * v1;
    out[2] = third + (wy - xz) * 2.0f * v0;
}

// The signed distance of the box's furthest corner from a plane: n its normal in the box's axes, d the centre's distance.
double Furthest(uint16_t cw, const float* hi, const float* lo, const float* n, float d) {
    const float x = n[0] > 0 ? hi[0] : lo[0], y = n[1] > 0 ? hi[1] : lo[1], z = n[2] > 0 ? hi[2] : lo[2];
    auto x87 = [cw](double v) { return X87PrecisionCW(cw, v); };
    return x87(x87(x87(x87(double(x) * n[0]) + x87(double(y) * n[1])) + x87(double(z) * n[2])) + d);
}

float CentreDistance(const float* at, const float* plane) {
    return at[2] * plane[2] + at[1] * plane[1] + at[0] * plane[0] + plane[3];
}

// f_005970b0(max, min, centre, turn, plane)
double BoxDistance(uint16_t cw, uint32_t max, uint32_t min, uint32_t centre, uint32_t turn, const float* plane) {
    const float* t = Ptr<float>(turn);
    const float q[4] = {t[0] * -1.0f, t[1], t[2], t[3]};
    float n[3];
    Rotate(q, plane, n);
    return Furthest(cw, Ptr<float>(max), Ptr<float>(min), n, CentreDistance(Ptr<float>(centre), plane));
}

// f_007b02c0(node, max, min, centre, turn): the deepest node of the area's tree that holds the whole box.
uint32_t DeepestNode(Ctx* c) {
    uint32_t node = R32(c->esp + 4);
    const uint32_t max = R32(c->esp + 8), min = R32(c->esp + 12), centre = R32(c->esp + 16), turn = R32(c->esp + 20);
    const double edge = double(*Ptr<float>(0xbc1488));
    const float* t = Ptr<float>(turn);
    const float q[4] = {t[0] * -1.0f, t[1], t[2], t[3]};
    const float *at = Ptr<float>(centre), *hi = Ptr<float>(max), *lo = Ptr<float>(min);
    while (!(R8(node + 0x58) & 3)) {
        const float* p = Ptr<float>(node);
        float n[3];
        Rotate(q, p, n);
        const float d = CentreDistance(at, p);
        // the plane's other side: every sign flipped, and rounding to nearest gives the same digits
        const float back[3] = {-n[0], -n[1], -n[2]};
        if (Furthest(c->fpu_cw, hi, lo, back, -d) >= edge) node = R32(node + 0x10);
        else if (Furthest(c->fpu_cw, hi, lo, n, d) >= edge) node = R32(node + 0x14);
        else break;
    }
    return node;
}
}  // namespace

extern "C" int GateQuatRotate(Ctx* c) {
    if (g_math_check && t_original[0]) return 0;
    const uint32_t out = R32(c->esp + 4), in = R32(c->esp + 8);
    float q[4];
    memcpy(q, Ptr<float>(c->ecx), sizeof q);
    if (g_math_check) {
        float mine[3], before[3];
        memcpy(before, Ptr<float>(in), sizeof before);
        memcpy(mine, before, sizeof mine);
        Rotate(q, in == out ? mine : before, mine);
        t_original[0] = true;
        f_00763550(c);
        t_original[0] = false;
        Count(0, memcmp(mine, Ptr<float>(out), sizeof mine) != 0);
        return 1;
    }
    Rotate(q, Ptr<float>(in), Ptr<float>(out));
    c->eax = out, c->ecx = in;
    c->esp += 12;
    return 1;
}

extern "C" int GateBoxDistance(Ctx* c) {
    if (g_math_check && t_original[1]) return 0;
    const double d = BoxDistance(c->fpu_cw, R32(c->esp + 4), R32(c->esp + 8), R32(c->esp + 12), R32(c->esp + 16),
                                 Ptr<float>(R32(c->esp + 20)));
    if (g_math_check) {
        t_original[1] = true;
        f_005970b0(c);
        t_original[1] = false;
        Count(1, memcmp(&d, &c->st[c->st_top & 7], sizeof d) != 0);
        return 1;
    }
    c->st_top = (c->st_top + 7) & 7;
    c->st[c->st_top] = d;
    c->esp += 4;
    return 1;
}

extern "C" int GateDeepestNode(Ctx* c) {
    if (g_math_check && t_original[2]) return 0;
    const uint32_t node = DeepestNode(c);
    if (g_math_check) {
        t_original[2] = true;
        f_007b02c0(c);
        t_original[2] = false;
        Count(2, node != c->eax);
        return 1;
    }
    c->eax = node;
    c->esp += 4;
    return 1;
}

// Seen in the phone's slow frames: finding the walkmesh triangle under a point (paths of characters that appear), and in
// an autosave the UTF-8 test of its texts.
namespace {
// f_007628c0: is the point inside the triangle, seen from above (x87 at the control word's precision).
bool InTriangle(uint16_t cw, const float* p, const float* a, const float* b, const float* c) {
    auto r = [cw](double v) { return X87PrecisionCW(cw, v); };
    const double px = p[0], py = p[1], ax = a[0], ay = a[1], bx = b[0], by = b[1], cx = c[0], cy = c[1];
    const double edge = *Ptr<double>(0xbbed18);
    if (!(r(r(r(px - ax) * r(ay - by)) + r(r(bx - ax) * r(py - ay))) >= edge)) return false;
    if (!(r(r(r(px - bx) * r(by - cy)) + r(r(py - by) * r(cx - bx))) >= edge)) return false;
    return r(r(r(cy - ay) * r(px - cx)) + r(r(py - cy) * r(ax - cx))) >= edge;
}

// f_00765cf0(mesh in ecx; node, point): the triangle of the mesh's quadtree under the point, or -1. `leaf` gets the node
// it was found in.
uint32_t Triangle(uint16_t cw, uint32_t mesh, const float* point, uint32_t node, uint32_t* leaf) {
    const float* n = Ptr<float>(node);
    if (n[0] > point[0] || point[0] > n[3] || n[1] > point[1] || point[1] > n[4]) return 0xffffffffu;
    if (R32(node + 0x24)) {
        for (int k = 0; k < 4; ++k) {
            const uint32_t found = Triangle(cw, mesh, point, R32(node + 0x24 + 4 * k), leaf);
            if (found != 0xffffffffu) return found;
        }
        return 0xffffffffu;
    }
    const int count = int(R32(node + 0x1c));
    const uint32_t list = R32(node + 0x18);
    for (int i = 0; i < count; ++i) {
        const uint32_t tri = R32(mesh + 0x88) + R32(list + 4 * uint32_t(i)) * 12;
        auto vertex = [&](int k) { return Ptr<float>(R32(mesh + 0xa4) + R32(tri + 4 * k) * 12); };
        if (InTriangle(cw, point, vertex(0), vertex(1), vertex(2))) {
            *leaf = node;
            return R32(list + 4 * uint32_t(i));
        }
    }
    return 0xffffffffu;
}

// f_008492e0(text, end): is it legal UTF-8, the bytes inside <tags> aside.
bool LegalUtf8(const uint8_t* p, const uint8_t* end) {
    const int8_t* extra = Ptr<int8_t>(0xbca320);  // trailing bytes by first byte
    bool tag = false;
    while (p < end) {
        const uint8_t lead = *p;
        uint32_t more = uint16_t(int16_t(extra[lead]));
        if (lead == '<') more = 0, tag = true;
        else if (lead == '>') more = 0, tag = false;
        else if (tag) more = 0;
        if (more >= uint32_t(end - p)) return false;
        if (!tag) {  // f_00848c40, the Unicode consortium's isLegalUTF8
            if (more > 3) return false;
            for (uint32_t k = more; k >= 2; --k)
                if (p[k] < 0x80 || p[k] > 0xbf) return false;
            if (more >= 1) {
                const uint8_t a = p[1];
                // ED and F4 have only an upper limit in the original
                const uint8_t least = lead == 0xe0 ? 0xa0 : lead == 0xf0 ? 0x90 : lead == 0xed || lead == 0xf4 ? 0 : 0x80;
                const uint8_t most = lead == 0xed ? 0x9f : lead == 0xf4 ? 0x8f : 0xbf;
                if (a < least || a > most) return false;
            }
            if (lead >= 0x80 && lead < 0xc2) return false;
            if (lead > 0xf4) return false;
        }
        p += more + 1;
    }
    return true;
}
}  // namespace

extern "C" int GateTriangle(Ctx* c) {
    if (g_math_check && t_original[3]) return 0;
    const uint32_t mesh = c->ecx, node = R32(c->esp + 4), point = R32(c->esp + 8);
    uint32_t leaf = 0;
    const uint32_t found = Triangle(c->fpu_cw, mesh, Ptr<float>(point), node, &leaf);
    const uint32_t last = R32(mesh + 0x38);
    if (g_math_check) {
        t_original[3] = true;
        const uint32_t before = R32(last) ? R32(last + 4) : 0;
        f_00765cf0(c);
        t_original[3] = false;
        Count(3, c->eax != found || (R32(last) && R32(last + 4) != (leaf ? leaf : before)));
        return 1;
    }
    if (leaf && R32(last)) W32(last + 4, leaf);
    c->eax = found;
    c->esp += 12;
    return 1;
}

extern "C" int GateUtf8(Ctx* c) {
    if (g_math_check && t_original[4]) return 0;
    const uint32_t text = R32(c->esp + 4), end = R32(c->esp + 8);
    const bool legal = LegalUtf8(Ptr<uint8_t>(text), Ptr<uint8_t>(end));
    if (g_math_check) {
        t_original[4] = true;
        f_008492e0(c);
        t_original[4] = false;
        Count(4, uint8_t(c->eax) != uint8_t(legal));
        return 1;
    }
    c->eax = legal;
    c->esp += 4;
    return 1;
}

// Two functions of d3dx9_35 that a frame goes through all the time (hooked in tools/recomp/d3dx9_35.py).
namespace {
// f_1034aa7c, D3DXMatrixMultiply (SSE): the same single-precision operations in the same order, no fused multiply-add.
void MatrixMultiply(const float* a, const float* b, float* out) {
#ifdef __clang__
#pragma clang fp contract(off)
#endif
    float x[16], y[16], r[16];
    memcpy(x, a, sizeof x);
    memcpy(y, b, sizeof y);
    for (int j = 0; j < 4; j++) {
        r[j] = (x[0] * y[j] + x[1] * y[4 + j]) + (x[2] * y[8 + j] + x[3] * y[12 + j]);
        r[4 + j] = ((x[4] * y[j] + x[5] * y[4 + j]) + x[6] * y[8 + j]) + x[7] * y[12 + j];
        r[8 + j] = ((x[8] * y[j] + x[9] * y[4 + j]) + x[10] * y[8 + j]) + x[11] * y[12 + j];
        r[12 + j] = (y[j] * x[12] + y[4 + j] * x[13]) + (y[8 + j] * x[14] + y[12 + j] * x[15]);
    }
    memcpy(out, r, sizeof r);
}

// f_102316b1, an effect's GetParameterByName: every parameter's name compared in turn. false: the name goes on behind a
// parameter's name ("a.b", "a[1]", "a@b"), which is left to the original. eax, ecx, edx: as the original leaves them.
bool ParameterByName(const Ctx* c, uint32_t& eax, uint32_t& ecx, uint32_t& edx) {
    const uint32_t self = c->ecx, name = R32(c->esp + 4), count = R32(self + 0xbc);
    eax = 0, ecx = c->ecx, edx = c->edx;
    uint32_t entry = count ? R32(self + 0xc0) : 0;
    for (uint32_t i = 0; i < count; i++, entry += 0x54) {
        const uint32_t object = R32(R32(self + 0xd4) + R32(entry + 0x18) * 4);
        const uint32_t base = R32(object + 0x48) ? R32(R32(self + 0x58) + 0x10) : R32(self + 0x24);
        ecx = base, edx = R32(entry + 4);
        const uint32_t offset = R32(edx + 8);
        if (!R32(offset + base) || !(offset + base + 4)) continue;
        uint32_t a = name, b = offset + base + 4;
        while (R8(a) == R8(b) && R8(a)) a++, b++;
        const uint8_t x = R8(a), y = R8(b);
        ecx = (base & ~0xffu) | x;
        if (x == y) {
            eax = entry;
            return true;
        }
        if (!y && (x == '.' || x == '@' || x == '[')) return false;
    }
    return true;
}
}  // namespace

extern "C" int GateMatrixMultiply(Ctx* c) {
    if (g_math_check && t_original[6]) return 0;
    const uint32_t out = R32(c->esp + 4), a = R32(c->esp + 8), b = R32(c->esp + 12);
    if (g_math_check) {
        float mine[16];
        MatrixMultiply(Ptr<float>(a), Ptr<float>(b), mine);
        t_original[6] = true;
        f_1034aa7c(c);
        t_original[6] = false;
        Count(6, memcmp(mine, Ptr<float>(out), sizeof mine) != 0 || c->eax != out || c->ecx != b || c->edx != out);
        return 1;
    }
    MatrixMultiply(Ptr<float>(a), Ptr<float>(b), Ptr<float>(out));
    c->eax = out, c->ecx = b, c->edx = out;
    c->esp += 16;
    return 1;
}

extern "C" int GateParameterByName(Ctx* c) {
    if (g_math_check && t_original[7]) return 0;
    uint32_t eax, ecx, edx;
    if (!ParameterByName(c, eax, ecx, edx)) return 0;
    if (g_math_check) {
        t_original[7] = true;
        f_102316b1(c);
        t_original[7] = false;
        Count(7, c->eax != eax || c->ecx != ecx || c->edx != edx);
        return 1;
    }
    c->eax = eax, c->ecx = ecx, c->edx = edx;
    c->esp += 16;
    return 1;
}

// Starting a dialogue finishes every animation by stepping it 2048 s ahead (f_00455490). Each animation event on the
// way restarts an emitter, and each restart asks for the sphere around the whole model again: over 100k walks of the
// same 190 nodes. The first answer is reused until the fast-forward ends.
namespace {
thread_local bool t_finishing;
thread_local std::unordered_map<uint32_t, std::array<uint32_t, 4>> t_spheres;
}  // namespace

extern "C" int GateFinishAnimations(Ctx* c) {
    if (t_finishing) return 0;
    struct Scope {
        Scope() { t_finishing = true, t_spheres.clear(); }
        ~Scope() { t_finishing = false; }
    } scope;
    f_00455490(c);
    return 1;
}

extern "C" int GateSphere(Ctx* c) {
    // only the emitter's question; the walk's own recursion returns elsewhere
    if (!t_finishing || R32(c->esp) != 0x0052c9df || t_original[8]) return 0;
    const uint32_t node = c->ecx, centre = R32(c->esp + 4), radius = R32(c->esp + 8);
    const auto it = t_spheres.find(node);
    if (it == t_spheres.end() || g_math_check) {
        t_original[8] = true;
        f_0054ff90(c);
        t_original[8] = false;
        const std::array<uint32_t, 4> now{R32(centre), R32(centre + 4), R32(centre + 8), R32(radius)};
        if (it == t_spheres.end()) t_spheres.emplace(node, now);
        else Count(8, it->second != now);
        return 1;
    }
    for (int i = 0; i < 3; i++) W32(centre + 4 * i, it->second[i]);
    W32(radius, it->second[3]);
    c->esp += 12;
    return 1;
}
