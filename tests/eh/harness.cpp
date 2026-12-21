// Loads the test PE into the real host runtime and runs its exports.
#include <unistd.h>

#include <cstring>

#include "win.h"

namespace native {
extern bool InitTestImage();
namespace {
void HostSp(Ctx* c) {
    char here;
    Return(c, uint32_t(reinterpret_cast<uintptr_t>(&here)));
}
void HostHeap(Ctx* c) {  // the address a fresh block gets stands in for the allocation level
    uint32_t p = HeapAlloc(64);
    HeapFree(p);
    Return(c, p);
}
const ImportDef kTest[] = {{"testhost.dll", "host_sp", HostSp}, {"testhost.dll", "host_heap", HostHeap}};
ImportRegistrar g_test(kTest);
}  // namespace
}  // namespace native

using namespace native;

int main(int argc, char** argv) {
    g_game_dir = ".";
    InitGuestMemory();
    GuestThread* t = AttachThread(1u << 20);
    if (!LoadImage(argv[1], &g_engine, kEngineBase)) Fatal("cannot load %s", argv[1]);
    g_engine_lo = g_engine.base;
    g_engine_hi = g_engine.base + g_engine.size;
    SetupStaticTls(t);
    uint32_t va = FindExport(g_engine, argc > 2 ? argv[2] : "run");
    if (!va) Fatal("no such export");
    uint32_t failures = GuestCall(va, {});
    Log("%s: %u failures", argc > 2 ? argv[2] : "run", failures);
    fflush(nullptr);
    _exit(failures ? 1 : 0);
}
