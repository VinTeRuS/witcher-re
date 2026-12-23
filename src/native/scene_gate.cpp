// Natively run or merged pieces of the engine's scene code (GATE_HOOKS in tools/recomp/game.py).
#include <cstring>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "guest.h"

using namespace native;

extern "C" {
void f_0059c880(Ctx* c);
void f_0059d560(Ctx* c);
void f_0059d6a0(Ctx* c);
void f_005bfa80(Ctx* c);
void f_005bfb70(Ctx* c);
void f_005bfc60(Ctx* c);
void f_005bfd50(Ctx* c);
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
thread_local bool t_walk = false;
thread_local std::vector<uint32_t> t_lit;
thread_local std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> t_under;

void Collect(uint32_t node) {
    if (!node) return;
    const uint8_t flags = R8(node + 0x5c);
    if ((flags & 1) && !(flags & 2)) return;  // the walk stops at these; they are not in t_under
    const uint32_t first = uint32_t(t_lit.size());
    if (int32_t(R32(R32(node + 0x60) + 4)) > 0) t_lit.push_back(node);
    Collect(R32(node + 0x10));
    Collect(R32(node + 0x14));
    t_under[node] = {first, uint32_t(t_lit.size())};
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
    if (t_walk) return 0;  // the call below
    t_lit.clear(), t_under.clear();
    Collect(R32(c->ecx + 0x1b4));
    t_walk = true;
    f_0059c880(c);
    t_walk = false;
    return 1;
}

// walk(node, fn, argument). For everything in the area f_0059c880 walks the nodes around it with one of four functions
// that do nothing at a node without lights, which is nearly all of them.
extern "C" int GateTreeWalk(Ctx* c) {
    if (!t_walk) return 0;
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

// Entry of the visibility pass for one node of the area's tree (f_005c0cf0): fetches the node's objects together. They
// lie all over the heap, and the pass used to wait for each in turn.
extern "C" void HookPrefetchNode(Ctx* c) {
    const uint32_t node = R32(c->esp + 4), leaf = node ? R32(node + 0x60) : 0;
    const int count = leaf ? int(R32(leaf + 0x64)) : 0;
    const uint32_t list = count > 1 ? R32(leaf + 0x60) : 0;
    for (int i = 0; list && i < count && i < 24; ++i) {
        const char* object = Ptr<char>(R32(list + 4 * uint32_t(i)));
        for (int at : {0, 0xfc, 0x148}) __builtin_prefetch(object + at);
    }
}
