// Native f_007f1f20: equality of two of the engine's strings {char* ptr; uint32_t capacity; char local[16]} (inline up to
// 16). The resource lookups call it for every entry they pass, seconds of a level load in the recompiled byte loop.
#include <cstring>

#include "guest.h"

using namespace native;

namespace {
const char* Text(uint32_t s) {
    const uint32_t capacity = R32(s + 4);
    const uint32_t p = !capacity ? 0 : capacity <= 16 ? s + 8 : R32(s);
    return p ? Ptr<char>(p) : "";
}
}  // namespace

// thiscall: ecx = one string, [esp + 4] = the other; al = equal.
extern "C" void __wrap_f_007f1f20(Ctx* c) {
    const char *a = Text(c->ecx), *b = Text(R32(c->esp + 4));
    c->eax = *a == *b && strcmp(a, b) == 0;  // most differ at the first byte: no call for those
    c->esp += 8;
}
