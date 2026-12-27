// The effect layer of the call queue (d3dx_thread, needs d3d_thread; both on by default, 0 turns off): the exe's ID3DXEffect setters and Begin/End
// are recorded into the same ring and run by the worker, which then also makes the device calls under them. The
// parameter queries only read what is fixed at creation and run at once; every other method drains the ring first
// (except a Release that does not free the effect).
namespace native {
namespace {

enum FxId { kFxSetBool, kFxSetInt, kFxSetFloat, kFxSetVector, kFxSetMatrix, kFxSetMatrixTranspose, kFxSetTexture, kFxSetTechnique,
            kFxBegin, kFxBeginPass, kFxCommitChanges, kFxEndPass, kFxEnd, kFxQueued, kFxRelease = kFxQueued, kFxOther };
constexpr QSpec kFxSpecs[kFxQueued] = {
    {"fx    SetBool", 3, {}},
    {"fx    SetInt", 3, {}},
    {"fx    SetFloat", 3, {}},
    {"fx    SetVector", 3, {{2, kBytes, 16}}},
    {"fx    SetMatrix", 3, {{2, kBytes, 64}}},
    {"fx    SetMatrixTranspose", 3, {{2, kBytes, 64}}},
    {"fx    SetTexture", 3, {}},
    {"fx    SetTechnique", 2, {}},
    {"fx    Begin", 3, {}},
    {"fx    BeginPass", 2, {}},
    {"fx    CommitChanges", 1, {}},
    {"fx    EndPass", 1, {}},
    {"fx    End", 1, {}},
};
constexpr uint32_t kFxSlot = kQSlots - kFxQueued;  // the effect methods own the last slots

int g_fx_mode = 0;
ImportFn g_fx_real[kFxQueued];
std::atomic<uint16_t> g_fx_cw{0x027f};
uint32_t g_fx_scratch = 0;                       // where a queued Begin writes its pass count
std::map<uint32_t, uint32_t> g_fx_technique;     // effect -> technique set; render thread only, like g_fx_passes
std::atomic<bool> g_fx_stale{false};             // something else may have changed a technique or freed an effect
std::map<std::pair<uint32_t, uint32_t>, uint32_t> g_fx_passes;  // (effect, technique) -> passes, learned by a waiting Begin

// On the worker: d3dx's recompiled code, as a guest thread of its own (the record's stack is in the ring: copy it).
template <int N> void FxReplay(Ctx* record) {
    static GuestThread* t = AttachThread(1u << 20);
    static Ctx ctx;
    const uint32_t bytes = 4 + 4 * kFxSpecs[N].args;
    ctx.fs_base = t->teb;
    ctx.stack_lo = t->stack_lo;
    ctx.stack_hi = t->stack_hi;
    ctx.fpu_cw = g_fx_cw.load(std::memory_order_relaxed);
    ctx.esp = t->stack_hi - 64 - bytes;
    memcpy(Ptr<void>(ctx.esp), Ptr<void>(record->esp), bytes);
    g_fx_real[N](&ctx);
}
template <size_t... N> void FxSlots(std::index_sequence<N...>) {
    ((g_qs[kFxSlot + N].fn = g_qs[kFxSlot + N].replay = FxReplay<N>, g_qs[kFxSlot + N].spec = &kFxSpecs[N],
      g_qs[kFxSlot + N].name = kFxSpecs[N].name), ...);
}

void FxStart() {
    g_fx_mode = g_q_mode ? SettingInt("d3dx_thread", 1) : 0;
    if (!g_fx_mode) return;
    FxSlots(std::make_index_sequence<kFxQueued>());
    g_fx_scratch = HeapAlloc(16);
    Log("d3d9: ID3DXEffect calls run on the second thread too");
}

// True: the call has been taken care of; false: the caller runs d3dx's function here and now.
bool FxCall(Ctx* c, FxId id, ImportFn real) {
    const uintptr_t self = ThreadSelf();
    if (!g_fx_mode || self == g_q_worker.load(std::memory_order_relaxed) || R32(c->esp) >= 0x10000000u) return false;  // d3dx calling itself
    if (id < kFxQueued) g_fx_real[id] = real;
    // A Release that is not the last one only counts down (ID3DXEffect keeps the count at +0x30, no queued call touches
    // it): the effect, its technique and its passes stay. The game makes one or two a frame.
    if (id == kFxRelease && R32(R32(c->esp + 4) + 0x30) >= 2) return false;
    if (g_q_producer.load(std::memory_order_relaxed) != self || id >= kFxQueued) {
        // What is remembered below changes by SetTechnique, by an effect's end (a new one may get its address) and by
        // other threads; the producer's getters and other methods only need the ring empty.
        if (id == kFxRelease || g_q_producer.load(std::memory_order_relaxed) != self) g_fx_stale.store(true);
        QDrain();
        return false;
    }
    const QSpec& s = kFxSpecs[id];
    uint32_t a[10];
    for (int i = 0; i < s.args; ++i) a[i] = Arg(c, i);
    // A handle below 2 GiB is a parameter name in the game's memory, which it may reuse at once.
    if (id <= kFxSetTechnique && a[1] && a[1] < 0x80000000u) {
        if (id == kFxSetTechnique) g_fx_stale.store(true);  // by name: which technique is current is not known
        QDrain();
        return false;
    }
    if (g_fx_stale.load(std::memory_order_relaxed) && g_fx_stale.exchange(false)) {
        g_fx_technique.clear();
        g_fx_passes.clear();
    }
    g_fx_cw.store(c->fpu_cw, std::memory_order_relaxed);
    if (id == kFxSetTechnique && a[1]) g_fx_technique[a[0]] = a[1];  // a null handle changes nothing
    if (id == kFxBegin) {
        const auto key = std::make_pair(a[0], g_fx_technique[a[0]]);
        const uint32_t out = a[1];
        auto it = g_fx_passes.find(key);
        if (it == g_fx_passes.end() || !out) {
            g_qs[kFxSlot + id].waits.fetch_add(1, std::memory_order_relaxed);
            QDrain();
            real(c);
            if (SUCCEEDED(HRESULT(c->eax)) && out) g_fx_passes[key] = R32(out);
            return true;
        }
        static const bool check = getenv("WITCHERRE_MATH_CHECK") != nullptr;
        if (check) {  // ask d3dx itself as well and hand the game its answer
            static uint64_t n = 0, differ = 0;
            QDrain();
            real(c);
            differ += FAILED(HRESULT(c->eax)) || R32(out) != it->second;
            if (!(n++ & 1023)) Log("math check: effect passes %llu/%llu differ", (unsigned long long)differ, (unsigned long long)n);
            return true;
        }
        W32(out, it->second);
        a[1] = g_fx_scratch;
    }
    QPush(kFxSlot + id, s, a, R32(c->esp));  // small: always fits
    Return(c, D3D_OK, s.args);
    return true;
}

}  // namespace
}  // namespace native

#include "d3dx_queue_wraps.inc"
