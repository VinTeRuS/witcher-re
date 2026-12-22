// Scene hot spots, wrapped at link time (-Wl,--wrap=f_<guest va>).
#include <cmath>
#include <cstring>
#include <unordered_map>

#include "guest.h"

using namespace native;

// Light selection (f_0070e730(object, vecA*, vecB*, colourA*, colourB*), this = light manager) runs for an object in
// the reflection pass and again in the main pass, with inputs that differ in the last bits (mirrored camera). Setting
// light_reuse (WITCHERRE_LIGHT_REUSE): 1 = the second call of a frame takes the first one's colours, 2 = compute both
// and log how far apart they are, 0 = original. Default 1.
namespace native {
extern std::atomic<uint64_t> g_frames;  // presented frames (d3d9.cpp)
}
namespace {
struct Selection {
    uint64_t frame;
    uint32_t mgr, lights, version;
    float in[6], out[6];
};
std::unordered_map<uint32_t, Selection> g_selections;  // by object; the guest renders from one thread
uint32_t U32(uint32_t a) { return *Ptr<uint32_t>(a); }
// The object's chosen lights ([+0x1b8] array, [+0x1bc] count).
uint32_t Lights(uint32_t object) {
    uint32_t n = U32(object + 0x1bc), h = n;
    for (uint32_t i = 0, p = U32(object + 0x1b8); i < n; i++) h = h * 31 + U32(p + 4 * i);
    return h;
}
}  // namespace

extern "C" void __real_f_0070e730(Ctx* c);
extern "C" void __wrap_f_0070e730(Ctx* c) {
    static const int mode = SettingInt("light_reuse", 1);
    if (!mode) return __real_f_0070e730(c);
    uint32_t object = U32(c->esp + 4), a = U32(c->esp + 8), b = U32(c->esp + 12);
    uint32_t outA = U32(c->esp + 16), outB = U32(c->esp + 20), mgr = c->ecx;
    uint64_t frame = g_frames.load(std::memory_order_relaxed);
    float in[6];
    memcpy(in, Ptr<void>(a), 12);
    memcpy(in + 3, Ptr<void>(b), 12);
    Selection& s = g_selections[object];
    // The scene's light version: when it moves, the original call also rebuilds the object's light list.
    const uint32_t version = U32(U32(mgr + 0x80) + 0x234);
    bool hit = s.frame == frame && s.mgr == mgr && s.version == version && s.lights == Lights(object);
    for (int i = 0; hit && i < 6; i++) hit = std::fabs(s.in[i] - in[i]) <= 1e-4f;
    if (hit && mode == 1) {
        memcpy(Ptr<void>(outA), s.out, 12);
        memcpy(Ptr<void>(outB), s.out + 3, 12);
        c->ret_target = U32(c->esp);
        c->esp += 4 + 0x14;  // `ret 0x14`
        return;
    }
    __real_f_0070e730(c);
    float out[6];
    memcpy(out, Ptr<void>(outA), 12);
    memcpy(out + 3, Ptr<void>(outB), 12);
    if (mode == 2) {
        static uint64_t calls, hits, off, other_lights;
        static float worst;
        if (hit) {
            float d = 0;
            for (int i = 0; i < 6; i++) d = std::fmax(d, std::fabs(s.out[i] - out[i]));
            hits++, worst = std::fmax(worst, d), off += d > 1.0f / 512, other_lights += s.lights != Lights(object);
        }
        if (++calls % 20000 == 0)
            Log("light: %llu calls, %llu reusable, worst colour difference %g, %llu above 1/512, %llu with other lights",
                (unsigned long long)calls, (unsigned long long)hits, worst, (unsigned long long)off,
                (unsigned long long)other_lights);
        if (hit) return;  // compare against the first result of the frame, as mode 1 would use it
    }
    s = {frame, mgr, Lights(object), version, {}, {}};
    memcpy(s.in, in, sizeof in);
    memcpy(s.out, out, sizeof out);
}
