// Natively run or merged pieces of the engine's scene code (GATE_HOOKS in tools/recomp/game.py).
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "crt.h"
#include "guest.h"
#include "runtime_fp.h"

using namespace native;

extern "C" {
void f_0059c880(Ctx* c);
void f_0059d560(Ctx* c);
void f_00455490(Ctx* c);
void f_0054ff90(Ctx* c);
void f_0044f750(Ctx* c);
void f_00454290(Ctx* c);
void f_007aac40(Ctx* c);
void f_005540f0(Ctx* c);
void f_00401000(Ctx* c);
void __real_f_0054d8d0(Ctx* c);
void f_007a3dd0(Ctx* c);
void f_0090dd30(Ctx* c);
void f_0090b990(Ctx* c);
void f_00419070(Ctx* c);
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
void f_00770f80(Ctx* c);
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
thread_local bool t_original[19];  // checking: the call underneath is the original's (what it calls is checked too)
uint64_t g_checked[19], g_differ[19];

void Count(int which, bool differs) {
    static const char* const kNames[19] = {"rotate", "box", "node", "walkmesh", "utf8", "visible list", "matrix", "parameter", "owner sphere", "name search", "has name", "find node", "walk segment", "anim tags", "box query", "particle push", "walk objects", "origin track", "bounding box"};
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

// The tag expression of an animation (and 0044f850, or 0044f810, not 0044f7c0, yes 0044eba0, has name 0044f750; the
// answer is the virtual call at slot 1 of the node). -1: a node of another kind (the original does the whole call).
namespace {
int TagsHold(uint32_t node, const uint32_t* words, uint32_t n) {
    const uint32_t fn = R32(R32(node) + 4);
    if (fn == 0x0044eba0u) return 1;  // the constant yes
    if (fn == 0x0044f750u) {
        const SameName same(node + 4);
        for (uint32_t i = 0; i < n; i++)
            if (same(words[i])) return 1;
        return 0;
    }
    if (fn == 0x0044f850u || fn == 0x0044f810u) {
        const int all = fn == 0x0044f850u;
        for (int32_t i = 0; i < int32_t(R32(node + 8)); i++) {
            const int v = TagsHold(R32(R32(node + 4) + 4 * i), words, n);
            if (v != all) return v < 0 ? v : !all;
        }
        return all;
    }
    if (fn == 0x0044f7c0u) {
        const uint32_t op = R32(node + 0x10);
        if (op > 1) return 0;
        const int v = TagsHold(R32(R32(node + 4)), words, n);
        return v < 0 ? v : v != (op == 0);
    }
    return -1;
}
}  // namespace

// f_00454290 (thiscall, name): splits the animation name into words (strtok into the stack buffer, pointers into the
// static vector at 00c558c8) and evaluates the expression at this + 0x44 on them. ~9 % of the main thread as x86.
extern "C" int GateAnimTags(Ctx* c) {
    constexpr uint32_t kWords = 64, kBuffer = 0x1ec;
    if (t_original[13] || !(R8(0x00c558d8) & 1)) return 0;  // the vector is not built yet
    const uint32_t esp = c->esp, name = R32(esp + 4), buffer = esp - 0x200;
    const size_t size = strlen(Str(name)) + 1;
    const uint32_t begin = R32(0x00c558cc), room = begin ? uint32_t(int32_t(R32(0x00c558d4) - begin) >> 2) : 0;
    if (size > kBuffer) return 0;
    memcpy(Str(buffer), Str(name), size);
    uint32_t words[kWords], n = 0;
    for (uint32_t w = StrTok(buffer, Ptr<char>(0x00b46bb8)); w; w = StrTok(0, Ptr<char>(0x00b47ad0))) {
        if (n == kWords || n == room) return 0;  // the original grows the vector
        words[n++] = w;
    }
    for (uint32_t i = 0; i < n; i++) W32(begin + 4 * i, words[i]);
    W32(0x00c558d0, begin + 4 * n);
    const uint32_t root = R32(c->ecx + 0x44);
    const int holds = TagsHold(root, words, n);
    if (holds < 0) return 0;
    if (g_math_check) {
        t_original[13] = true;
        f_00454290(c);
        t_original[13] = false;
        bool differs = (c->eax & 0xff) != uint32_t(holds) || R32(0x00c558d0) != begin + 4 * n;
        for (uint32_t i = 0; i < n; i++) differs |= R32(begin + 4 * i) != words[i];
        Count(13, differs);
        return 1;
    }
    c->eax = uint32_t(holds);
    c->esp = esp + 8;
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

// The walk over the walkmesh's triangles in the segment test (f_00771780, ~400 calls a frame, 40 % of the script command
// "path between two creatures"), natively over the live mesh: nothing is kept between calls. FP is single and unfused, as the SSE.
namespace {
// f_007648f0: do the segments a-b and c-d cross.
bool Cross(uint16_t cw, const float* a, const float* b, const float* c, const float* d) {
#ifdef __clang__
#pragma clang fp contract(off)
#endif
    auto r = [cw](double v) { return X87PrecisionCW(cw, v); };
    const float ux = b[0] - a[0], uy = b[1] - a[1], wx = a[0] - c[0], wy = a[1] - c[1], vx = d[0] - c[0], vy = d[1] - c[1];
    const float den = vy * ux - vx * uy;
    if (den == 0) return false;
    const float along = vx * wy - vy * wx;
    const double limit = r(fabs(double(den)));
    if (r(fabs(double(along))) > limit || 0 > den * along) return false;
    const double other = r(r(double(ux) * wy) - r(double(uy) * wx));
    if (r(fabs(other)) > limit) return false;
    return !(0 > den * float(other));
}

// f_00770f80(tri, xs, ys, any): from the triangle under the start, over every neighbour whose shared edge the corridor
// (xs, ys: four corners) covers or crosses; false if that meets an edge without a neighbour or, unless `any`, a triangle
// of material 0. -1: a mesh the original would read stale stack values for (left to it).
int Corridor(uint16_t cw, uint32_t mesh, uint32_t start, const float* xs, const float* ys, bool any) {
#ifdef __clang__
#pragma clang fp contract(off)
#endif
    static thread_local std::vector<uint32_t> todo, seen;  // seen[tri] == stamp: queued
    static thread_local uint32_t stamp = 0;
    const int32_t vertices = int32_t(R32(mesh + 0x80)), faces = int32_t(R32(mesh + 0x84));
    if (int32_t(start) < 0 || int32_t(start) >= faces) return -1;
    if (seen.size() < size_t(faces)) seen.resize(size_t(faces), 0);
    if (!++stamp) std::fill(seen.begin(), seen.end(), 0), stamp = 1;
    const uint32_t tris = R32(mesh + 0x88), verts = R32(mesh + 0xa4);
    const float eps = *Ptr<float>(0xb43a04), negative = *Ptr<float>(0xbbed84), zero = *Ptr<float>(0xb436bc);
    float quad[4][2];
    for (int k = 0; k < 4; ++k) quad[k][0] = xs[k], quad[k][1] = ys[k];
    todo.assign(1, start), seen[start] = stamp;
    while (!todo.empty()) {
        const uint32_t tri = todo.back();
        todo.pop_back();
        float t[3][2] = {};
        for (int k = 0; verts && k < 3; ++k) {
            const uint32_t v = R32(tris + tri * 12 + 4 * k);
            if (int32_t(v) < vertices) memcpy(t[k], Ptr<float>(verts + v * 12), 8);
        }
        if (!any && !R8(R32(mesh + 0x8c) + tri)) return 0;
        bool inside[3];  // the triangle's corner is inside the corridor
        for (int e = 0; e < 3; ++e) {
            float side = 0;
            inside[e] = true;
            for (int k = 0; k < 4; ++k) {
                const float qx = xs[k], qy = ys[k], dx = xs[(k + 1) & 3] - qx, rel = t[e][0] - qx,
                            dy = ys[(k + 1) & 3] - qy;
                float v;
                if (eps > fabsf(dx)) {  // a vertical side
                    if (eps > fabsf(rel)) continue;
                    if (dy > eps) v = rel;
                    else if (negative > dy) v = zero - rel;
                    else continue;
                } else {
                    v = dy / dx;
                    v = v * rel;
                    v = v > t[e][1] - qy ? dx : zero - dx;
                }
                if (v == 0) continue;
                if ((side > 0 && 0 > v) || (0 > side && v > 0)) {
                    inside[e] = false;
                    break;
                }
                if (side == 0) side = v;
            }
        }
        bool over[3];  // the edge from this corner to the next one is covered or crossed
        for (int e = 0; e < 3; ++e) {
            const int n = (e + 1) % 3;
            over[e] = inside[e] || inside[n];
            for (int k = 0; !over[e] && k < 4; ++k) over[e] = Cross(cw, t[e], t[n], quad[k], quad[(k + 1) & 3]);
        }
        const uint32_t adjacent = R32(mesh + 0xa0) + tri * 12;
        for (int e = 0; e < 3; ++e) {
            if (!over[e]) continue;
            const uint32_t next = R32(adjacent + 4 * e);
            if (int32_t(next) >= faces) return -1;
            if (int32_t(next) >= 0 && seen[next] == stamp) continue;
            if (int32_t(next) < 0) return 0;
            todo.push_back(next), seen[next] = stamp;
        }
    }
    return 1;
}
}  // namespace

extern "C" int GateCorridor(Ctx* c) {
    if (g_math_check && t_original[12]) return 0;
    const int found = Corridor(c->fpu_cw, c->ecx, R32(c->esp + 4), Ptr<float>(R32(c->esp + 8)),
                               Ptr<float>(R32(c->esp + 12)), R32(c->esp + 16) != 0);
    if (found < 0) return 0;
    if (g_math_check) {
        t_original[12] = true;
        f_00770f80(c);
        t_original[12] = false;
        Count(12, c->eax != uint32_t(found));
        return 1;
    }
    c->eax = uint32_t(found);
    c->esp += 20;
    return 1;
}

// f_007aac40 (thiscall, query): the quadtree asked for what meets a box (the walk test of the path search). A small box
// goes down into the one quarter it is in, a smaller one than the node into each it covers; else the node's own list
// (a std::set at +28) is tried. The leaf tests are the game's own virtual calls; the walk between them is native.
namespace {
// Do the two intervals meet, in the original's order of comparisons (false for NaN as comiss leaves it).
bool Meets(float low, float high, float qlow, float qhigh) {
    if (low >= qlow && qhigh >= low) return true;
    return qlow >= low && (high >= qhigh || high >= qlow);
}

uint32_t BoxQuery(Ctx* c, uint32_t node, uint32_t query) {
    const uint32_t esp = c->esp;  // the call's own: return address, then the query
    auto ask = [c, esp, query](uint32_t object) -> uint32_t {  // object->slot1(query)
        const uint32_t table = R32(object), fn = R32(table + 4);
        if (fn == 0x007aac40u) {
            c->esp = esp - 0x20;
            W32(c->esp, 0x007aac93u);
            W32(c->esp + 4, query);
            const uint32_t found = BoxQuery(c, object, query);
            c->esp = esp;
            return found;
        }
        c->esp = esp - 0x1c;
        W32(c->esp, query);
        W32(c->esp -= 4, 0x007aac93u);
        c->ecx = object, c->edx = table, c->eax = fn;
        RecompDispatch(c, fn);
        c->esp = esp;
        return c->eax;
    };
    auto F = [](uint32_t a) { return *Ptr<float>(a); };
    // f_007aa580: which quarters (split at the node's middle) the box covers
    const float half = F(0x00b41ec4), my = (F(node + 0x10) + F(node + 0xc)) * half, mx = (F(node + 8) + F(node + 4)) * half;
    const bool right = F(query + 8) >= mx, left = !(F(query + 0x14) >= mx), top = F(query + 0xc) >= my,
               bottom = !(F(query + 0x18) >= my);
    bool in[4] = {};
    if (right) in[3] = top || !bottom, in[1] = !top;
    else if (!left) {
        if (top) in[2] = in[3] = true;
        else in[0] = in[1] = true, in[2] = in[3] = !bottom;
    } else if (top) in[2] = true;
    else in[0] = true, in[2] = !bottom;
    for (int i = 0; i < 4; i++) W8(esp + 4 + i, in[i]);  // the original keeps them in its argument slot
    const int quarters = in[0] + in[1] + in[2] + in[3];
    const float width = F(node + 8) - F(node + 4);
    if (quarters == 1) {
        int i = 0;
        while (!in[i]) i++;
        if (const uint32_t child = R32(node + 0x14 + 4 * i)) return ask(child);
    } else if (width > F(0x00b41eb8)) {
        float dx = F(query + 0x14) - F(query + 8);
        const float dy = F(query + 0x18) - F(query + 0xc);
        if (!(dx > dy)) dx = dy;
        dx *= F(0x00b41ebc);
        if (width > dx) {
            for (int i = 0; i < 4; i++)
                if (in[i] && R32(node + 0x14 + 4 * i) && ask(R32(node + 0x14 + 4 * i))) return 1;
            return 0;
        }
    }
    const uint32_t set = node + 0x28;
    for (uint32_t at = R32(R32(node + 0x38)); at != R32(set + 0x10);) {
        bool skip = false;
        if (const uint32_t without = R32(query + 0x34)) {
            const uint32_t id = R32(R32(at + 0xc) + 8), list = R32(without);
            for (int32_t i = 0; !skip && i < int32_t(R32(without + 4)); i++) skip = R32(R32(list + 4 * i) + 4) == id;
        }
        if (!skip) {
            const uint32_t item = R32(at + 0xc);
            if (Meets(F(item + 0xc), F(item + 0x18), F(query + 8), F(query + 0x14)) &&
                Meets(F(item + 0x10), F(item + 0x1c), F(query + 0xc), F(query + 0x18)) &&
                Meets(F(item + 0x14), F(item + 0x20), F(query + 0x10), F(query + 0x1c)) && ask(R32(at + 0xc)))
                return 1;
        }
        // f_004f2630: the set's next node (MSVC tree: left, parent, right, ..., isnil at 0x11)
        if (R8(at + 0x11)) break;  // unreachable: the original calls the CRT's invalid parameter handler
        uint32_t next = R32(at + 8);
        if (!R8(next + 0x11)) {
            while (!R8(R32(next) + 0x11)) next = R32(next);
        } else {
            for (next = R32(at + 4); !R8(next + 0x11) && at == R32(next + 8); next = R32(next + 4)) at = next;
        }
        at = next;
    }
    return 0;
}
}  // namespace

extern "C" int GateBoxQuery(Ctx* c) {
    if (t_original[14]) return 0;
    const uint32_t esp = c->esp, query = R32(esp + 4), tree = c->ecx;
    const uint32_t found = BoxQuery(c, tree, query);
    c->esp = esp;
    if (g_math_check) {  // the leaf tests run twice; the original's own calls are not checked again
        t_original[14] = true;
        W32(esp + 4, query);
        c->ecx = tree;  // the leaf calls changed it
        f_007aac40(c);
        t_original[14] = false;
        Count(14, c->eax != found);
        return 1;
    }
    c->eax = found;
    c->esp = esp + 8;
    return 1;
}

// f_005540f0 (thiscall, particle): pushes the particle out of the emitter's capsules (a ball when the length is 0).
// Single precision as the SSE, the square root and division as the x87 under its control word.
extern "C" int GateParticlePush(Ctx* c) {
#ifdef __clang__
#pragma clang fp contract(off)
#endif
    if (t_original[15]) return 0;
    const uint32_t self = c->ecx, particle = R32(c->esp + 4);
    float* const at = Ptr<float>(particle + 4);
    const float before[3] = {at[0], at[1], at[2]};
    if (!R8(particle + 0x64)) {
        const float k = *Ptr<float>(0x00b41ebc), one = *Ptr<float>(0x00b41ec8), zero = *Ptr<float>(0x00b41f60);
        for (int32_t i = 0; i < int32_t(R32(self + 0x114)); i++) {
            const uint32_t capsule = R32(self + 0x110) + 0x7c * i;
            auto F = [capsule](uint32_t o) { return *Ptr<float>(capsule + o); };
            const float length = F(0x78), radius = F(0x74);
            float x = F(0xc), y = F(0x10), z = F(0x14);
            if (!(length == zero)) {  // the point of the axis nearest to the particle
                const float a = F(0x34), b = F(0x38), q = F(0x3c), w = F(0x40);
                const float dz = at[2] - z, dx = at[0] - x, dy = at[1] - y;
                const float ux = (a * q + b * w) * k, uy = (q * w - a * b) * k, uz = one - (q * q + b * b) * k;
                float t = uz * dz + uy * dy;
                t = t + ux * dx;
                if (0.0f > t) t = 0.0f;
                if (t > length) t = length;
                x = ux * t + x, y = uy * t + y, z = uz * t + z;
            }
            const float dx = at[0] - x, dy = at[1] - y, dz = at[2] - z;
            float d2 = dz * dz + dy * dy;
            d2 = d2 + dx * dx;
            if (!(radius * radius > d2)) continue;
            const double root = X87PrecisionCW(c->fpu_cw, sqrt(double(d2)));
            const float scale = float(X87PrecisionCW(c->fpu_cw, double(radius) / root));
            at[0] = dx * scale + x, at[1] = dy * scale + y, at[2] = dz * scale + z;
        }
    }
    if (g_math_check) {
        const float now[3] = {at[0], at[1], at[2]};
        memcpy(at, before, 12);
        t_original[15] = true;
        f_005540f0(c);
        t_original[15] = false;
        Count(15, memcmp(at, now, 12) != 0);
        return 1;
    }
    c->esp += 8;
    return 1;
}

// f_0090dd30(area, x0, y0, x1, y1, self, a7, _, a9 hit, a10, a11, a12, radius): the walk test against the area's
// creatures, sorted by x (f_00896760 finds the first): those whose circle meets the segment are asked f_0090b990, which
// is pure but for *hit. The compares are the original's (false for NaN), the distances x87 under its control word.
namespace {
uint32_t WalkObjects(Ctx* c, uint32_t esp) {
#ifdef __clang__
#pragma clang fp contract(off)
#endif
    auto F = [](uint32_t a) { return *Ptr<float>(a); };
    auto FW = [](uint32_t a, float v) { *Ptr<float>(a) = v; };
    const uint16_t cw = c->fpu_cw;
    auto r = [cw](double v) { return X87PrecisionCW(cw, v); };
    const uint32_t area = R32(esp + 4), self = R32(esp + 0x18), a7 = R32(esp + 0x1c), hit = R32(esp + 0x24),
                   a10 = R32(esp + 0x28);
    const float x0 = F(esp + 8), y0 = F(esp + 0xc), x1 = F(esp + 0x10), y1 = F(esp + 0x14);
    if (x1 == x0 && y1 == y0) return 1;
    if (!self) return 0;
    // f_007cdf30(x, 2): the radius at x+18, scaled if x+10 is set
    auto radiusOf = [&F](uint32_t info) {
        float v = F(info + 0x18);
        if (R32(info + 0x10)) v = v * F(0x00c50bb0);
        return v;
    };
    float radius = F(esp + 0x34);
    if (radius == F(0x00b41e88)) radius = radiusOf(self);
    const float pad = radius + F(0x00b41e60);
    const uint32_t id1 = R32(self + 0x30), id2 = R32(self + 0x34);
    const float dy = y1 - y0, dx = x1 - x0;
    const float maxx = x1 > x0 ? x1 : x0, minx = x0 > x1 ? x1 : x0, maxy = y1 > y0 ? y1 : y0, miny = y0 > y1 ? y1 : y0;
    float m = 0, at0 = 0, k = 0;
    if (dx != 0) {
        m = dy / dx;
        const double m2 = r(double(m) * double(m));
        at0 = y0 - m * x0;
        k = float(r(sqrt(r(1.0 / r(m2 + 1.0)))));
    }
    // the direction, normalized with rsqrtss into a local nothing reads; its first run makes two constants
    if ((R32(0x00c51670) & 3) != 3) {
        FW(esp - 0x18, dx), FW(esp - 0x14, dy), FW(esp - 0x10, 0.0f);
        c->esp = esp - 0x64;
        W32(c->esp -= 4, esp - 0x18);
        W32(c->esp -= 4, esp - 0xc);
        W32(c->esp -= 4, 0x0090dea2u);
        f_00419070(c);
    }
    const uint32_t items = R32(area + 0x4bc), objects = R32(area + 0x4ac), ids = R32(area + 0x49c);
    const float from = minx - pad;
    int32_t lo = 1, hi = items ? int32_t(R32(area + 0x4c0) - items) : 0;  // f_00896760: the first with x >= from
    int32_t first = -1;
    while (items && lo <= hi) {
        const int32_t mid = (lo + hi) / 2;
        const float x = F(R32(objects + 4 * R8(items + mid - 1)) + 0x154c);
        if (from > x) lo = mid + 1;
        else if (x > from) hi = mid - 1;
        else {
            first = mid - 1;
            break;
        }
    }
    uint32_t i = uint32_t(first >= 0 ? first : lo - 1);
    const uint32_t count = ids ? uint32_t(int32_t(R32(area + 0x4a0) - ids) >> 2) : 0;
    for (; i < count; i++) {
        const uint32_t id = R32(R32(area + 0x49c) + 4 * R8(R32(area + 0x4bc) + i));
        if (id == id1) continue;
        const uint32_t object = R32(R32(area + 0x4ac) + 4 * R8(R32(area + 0x4bc) + i));
        const uint32_t place = R32(object + 0x350) + 0x18;
        const float px = F(place), py = F(place + 4);
        if (px > maxx + pad) break;
        if (miny - pad > py || py > maxy + pad) continue;
        if (!R32(esp + 0x30)) {
            if (id == id2) continue;
            const uint32_t list = R32(self + 0x38);
            bool excluded = false;  // f_005bb320 counts them
            for (int32_t j = 0; !excluded && j < int32_t(R32(self + 0x3c)); j++) excluded = R32(list + 4 * j) == id;
            if (excluded) continue;
        }
        if (R32(esp + 0x2c) && R32(R32(object + 0x768) + 0xc)) continue;
        const double R = r(double(radiusOf(R32(object + 0x768))) + double(radius));
        const double R2 = r(R * R);
        if (!(dx != 0)) {  // a segment along y
            const float limit = float(R2);
            if (miny >= py) {
                const float a = minx - px, b = miny - py;
                const float d2 = a * a + b * b;
                if (!(limit >= d2)) continue;
            } else if (py >= maxy) {
                const float a = maxx - px, b = maxy - py;
                const float d2 = a * a + b * b;
                if (!(limit >= d2)) continue;
            } else {
                const float reach = float(R);
                if (!(px >= minx - reach) || !(reach + maxx >= px)) continue;
            }
        } else {
            const float line = px * m + at0, off = py - line;
            const double across = r(double(float(fabs(double(off)))) * double(k));
            if (!(R > across)) continue;
            const float e = float(across);
            float s = line > py ? -1.0f : 1.0f;
            s = s * e;
            s = s * k;
            s = s * m;
            const float cx = s + px;
            const double half = r(sqrt(r(R2 - r(across * across))));
            const float h = float(r(double(k) * half));
            const float low = cx - h, high = h + cx;
            if (!(low >= minx) && !(high >= minx)) continue;
            if (!(maxx >= low) && !(maxx >= high)) continue;
        }
        // f_0090b990(self, {px, py, 0}, id, x0, y0, R, a7, a10, hit): stdcall
        c->esp = esp - 0x64;
        W32(c->esp -= 4, hit);
        W32(c->esp -= 4, a10);
        W32(c->esp -= 4, a7);
        c->esp -= 12;
        FW(c->esp + 8, float(R)), FW(c->esp + 4, y0), FW(c->esp, x0);
        W32(c->esp -= 4, id);
        c->esp -= 12;
        FW(c->esp, px), FW(c->esp + 4, py), FW(c->esp + 8, 0.0f);
        W32(c->esp -= 4, self);
        c->ecx = area;
        W32(c->esp -= 4, 0x0090e10eu);
        f_0090b990(c);
        if (!c->eax) return 0;
    }
    if (hit) W32(hit, 0x7f000000u);
    return 1;
}
}  // namespace

extern "C" int GateWalkObjects(Ctx* c) {
    if (t_original[16]) return 0;
    const uint32_t esp = c->esp, hit = R32(esp + 0x24), before = hit ? R32(hit) : 0;
    const uint32_t found = WalkObjects(c, esp);
    c->esp = esp;
    if (g_math_check) {  // the pure test f_0090b990 runs twice
        const uint32_t now = hit ? R32(hit) : 0;
        if (hit) W32(hit, before);
        t_original[16] = true;
        f_0090dd30(c);
        t_original[16] = false;
        Count(16, c->eax != found || (hit && R32(hit) != now));
        return 1;
    }
    c->eax = found;
    c->esp = esp + 4;
    return 1;
}

// f_007a3dd0(node, out): searches an animation's node tree, depth first, for a node "ORIGIN" that moves: its position
// key farthest from the start (the first of equal ones) gives a new 0x38-byte object with that distance and the key's
// time. It asked _stricmp through the import table at every node, and took the lengths through x87.
namespace {
struct Origin {
    float length, time;
};
bool FindOrigin(uint32_t node, uint16_t cw, const SameName& same, Origin& found) {
#ifdef __clang__
#pragma clang fp contract(off)
#endif
    auto F = [](uint32_t a) { return *Ptr<float>(a); };
    auto r = [cw](double v) { return X87PrecisionCW(cw, v); };
    auto still = [](float v) { return 0.001f > v && v > -0.001f; };  // false for NaN
    const int32_t count = int32_t(R32(node + 0x6c));
    for (int32_t i = 0; i < count; i++) {
        const uint32_t child = R32(R32(node + 0x68) + 4 * i);
        if (same(child + 0x20) && int32_t(R32(child + 0x78)) > 0) {
            const uint32_t track = R32(child + 0x74), stride = (R8(track + 0xa) & 0xf0) == 0x10 ? 36 : 12;
            const int32_t keys = *Ptr<uint16_t>(track + 4);
            uint32_t at = R32(child + 0x80) + 4 * *Ptr<uint16_t>(track + 8);
            float max = 0, x = 0, y = 0;
            for (int32_t k = 0; k < keys; k++, at += stride) {
                const float px = F(at), py = F(at + 4);
                const double length = r(sqrt(r(r(double(px) * px) + r(double(py) * py))));
                if (!(length > max) || (still(px) && still(py))) continue;
                max = float(length), x = px, y = py;
                found = {max, F(R32(child + 0x80) + 4 * (*Ptr<uint16_t>(track + 6) + k))};
            }
            if (!(still(x) && still(y))) return true;
        }
        if (FindOrigin(R32(R32(node + 0x68) + 4 * i), cw, same, found)) return true;
    }
    return false;
}
}  // namespace

extern "C" int GateOriginTrack(Ctx* c) {
    if (t_original[17]) return 0;
    const uint32_t esp = c->esp, node = R32(esp + 4), out = R32(esp + 8);
    Origin found{};
    const bool moves = FindOrigin(node, c->fpu_cw, SameName(0x00b4cde0), found);
    if (g_math_check) {
        t_original[17] = true;
        f_007a3dd0(c);
        t_original[17] = false;
        const uint32_t made = moves ? R32(out) : 0;
        Count(17, ((c->eax & 0xff) != 0) != moves ||
                      (moves && (!made || memcmp(Ptr<float>(made + 4), &found.length, 4) || memcmp(Ptr<float>(made + 8), &found.time, 4))));
        return 1;
    }
    uint32_t made = 0;
    if (moves) {
        c->esp = esp - 0x40;
        W32(c->esp -= 4, 0x38);
        W32(c->esp -= 4, 0x007a3fccu);
        f_00401000(c);  // operator new
        c->esp = esp;
        if ((made = c->eax)) {
            W32(made, 0x00bbfb14u);
            W32(made + 0x34, 0);
            const uint32_t fill = R32(0x00ee6a54u);
            for (uint32_t at = 4; at <= 0x30; at += 4) W32(made + at, fill);
        }
        W32(out, made);
        *Ptr<float>(made + 4) = found.length;
        *Ptr<float>(made + 8) = found.time;
    }
    c->eax = moves ? (made & ~0xffu) | 1 : 0;
    c->esp = esp + 4;
    return 1;
}

// f_0054d8d0 (thiscall: min*, max*, scale; `ret 0xc`): grows the box by every face vertex of the node's mesh, turned
// into the frame of the object's owner, then asks the child nodes (slot 0xbc). The original turns a vertex again for
// every face that uses it; here once per mesh, the min/max walk stays in the original's order (same bits). Wrapped at
// link time (Makefile): no regeneration needed.
namespace {
void BoundingBox(Ctx* c) {
    const uint32_t esp = c->esp, self = c->ecx, ret = R32(esp);
    const uint32_t min = R32(esp + 4), max = R32(esp + 8), frame = esp - 0xb4;  // the original's esp: same guest locals
    auto call = [c](uint32_t object, uint32_t slot, uint32_t at, uint32_t from) {
        const uint32_t fn = R32(R32(object) + slot);
        c->esp = at;
        W32(c->esp -= 4, from);
        c->ecx = object;
        if (fn == 0x0054d8d0u) BoundingBox(c);
        else RecompDispatch(c, fn);
        return c->eax;
    };
    auto F = [](uint32_t a) { return Ptr<float>(a); };
    const uint32_t mesh = call(self, 0x3c, frame, 0x0054d8e7u);
    const float scale = *F(self + 0xb8) * *F(esp + 12);
    if (mesh) {
        float* pos = F(frame + 0x30);
        float* turn = F(frame + 0x70);
        pos[0] = pos[1] = pos[2] = 0;
        turn[0] = 1, turn[1] = turn[2] = turn[3] = 0;
        W32(frame - 4, frame + 0x70);
        W32(frame - 8, frame + 0x30);
        call(mesh, 0x10, frame - 8, 0x0054d962u);
        uint32_t geom = R32(mesh + 0x50);
        if ((R8(geom + 0xa0) & 0x21) != 0x21) geom = 0;  // the original reads through the null too
        const uint32_t data = R32(geom + 0xac), owner = R32(mesh + 0xe0);
        const int32_t faces = int32_t(R32(data + 0x74));
        const uint32_t face = R32(data + 0x70), verts = R32(data + 4);
        const float q[4] = {turn[0], turn[1], turn[2], turn[3]}, at[3] = {pos[0], pos[1], pos[2]};
        float back[4], origin[3] = {};
        if (faces > 0) {
            back[0] = *F(owner + 0xd8) * *F(0x00b41e88);
            for (int k = 1; k < 4; ++k) back[k] = *F(owner + 0xd8 + 4 * k);
            for (int k = 0; k < 3; ++k) origin[k] = *F(owner + 0xc0 + 4 * k);
        }
        constexpr uint32_t kCache = 1u << 14;
        struct Turned {
            uint32_t stamp;
            float u[3];
        };
        static thread_local std::vector<Turned> cache;  // not an array: every thread's TLS block would carry it
        static thread_local uint32_t stamp = 0;
        if (cache.empty()) cache.resize(kCache);
        if (!++stamp) cache.assign(kCache, {}), stamp = 1;
        float* lo = F(min);
        float* hi = F(max);
        for (int32_t i = 0; i < faces; ++i) {
            for (int k = 0; k < 3; ++k) {
                const uint32_t v = R32(face + 0x20 * uint32_t(i) + 0x14 + 4 * k);
                Turned other, &t = v < kCache ? cache[v] : other;
                if (v >= kCache || t.stamp != stamp) {
                    const float* p = F(verts + v * 12);
                    const float scaled[3] = {p[0] * scale, p[1] * scale, p[2] * scale};
                    float r[3];
                    Rotate(q, scaled, r);
                    const float moved[3] = {r[0] + at[0] - origin[0], r[1] + at[1] - origin[1], r[2] + at[2] - origin[2]};
                    Rotate(back, moved, t.u);
                    t.stamp = stamp;
                }
                // comiss/ja as the original takes them: on equal values and NaN the new one wins
                for (int a = 0; a < 3; ++a) lo[a] = t.u[a] > lo[a] ? lo[a] : t.u[a];
                for (int a = 0; a < 3; ++a) hi[a] = hi[a] > t.u[a] ? hi[a] : t.u[a];
            }
        }
    }
    for (int32_t i = 0; i < int32_t(R32(self + 0xd4)); ++i) {
        const uint32_t child = R32(R32(self + 0xd0) + 4 * uint32_t(i));
        *F(frame - 4) = scale;
        W32(frame - 8, max);
        W32(frame - 12, min);
        call(child, 0xbc, frame - 12, 0x0054dc40u);
    }
    c->ret_target = ret;
    c->esp = esp + 16;
}
}  // namespace

extern "C" void __wrap_f_0054d8d0(Ctx* c) {
    if (t_original[18]) return __real_f_0054d8d0(c);
    if (!g_math_check) return BoundingBox(c);
    const uint32_t esp = c->esp, self = c->ecx;
    float* box[2] = {Ptr<float>(R32(esp + 4)), Ptr<float>(R32(esp + 8))};
    float before[6], mine[6];
    for (int k = 0; k < 6; ++k) before[k] = box[k / 3][k % 3];
    BoundingBox(c);
    for (int k = 0; k < 6; ++k) mine[k] = box[k / 3][k % 3], box[k / 3][k % 3] = before[k];
    c->esp = esp, c->ecx = self;
    t_original[18] = true;
    __real_f_0054d8d0(c);
    t_original[18] = false;
    for (int k = 0; k < 6; ++k) before[k] = box[k / 3][k % 3];
    Count(18, memcmp(mine, before, sizeof mine) != 0);
}
