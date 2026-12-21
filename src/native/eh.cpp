// MSVC exception handling of MSVCR80 (host code here, so the search is ours): C++ throw/catch over the guest fs:[0]
// chain, SEH frames (_except_handler3/4) and the landings of the recompiled try blocks (runtime.h). A catch leaves
// the host frames between the throw and the landing by longjmp, so none of them may hold C++ objects or locks.
#include <cstdlib>
#include <cstring>
#include <vector>

#include "win.h"

namespace native {

extern thread_local Ctx* tl_ctx;  // runtime.cpp

namespace {

constexpr uint32_t kCppCode = 0xe06d7363u;
constexpr uint32_t kCppMagic = 0x19930520u;
constexpr uint32_t kNonContinuable = 1, kUnwinding = 2, kExitUnwind = 4;
constexpr uint32_t kChainEnd = 0xffffffffu;
constexpr uint32_t kRecordSize = 80, kContextSize = 0x2cc;

// The host side of one live registration with try blocks; entries are ordered by node address, newest (lowest) last.
struct Landing {
    jmp_buf host;
    uint32_t node;
    uint32_t target;
    Ctx* guest_ctx;  // the installing function's context
    Ctx* host_ctx;   // tl_ctx at the install
};
// A catch block that is running.
struct Catch {
    jmp_buf host;   // lands a try nested in this catch block
    uint32_t next;  // its continuation address
    uint32_t node;
    int32_t try_high, catch_high;
    uint32_t record[8];  // EXCEPTION_RECORD up to the three C++ parameters, for `throw;`
};
constexpr int kLandings = 4096, kCatches = 64;

}  // namespace

struct EhState {
    Landing* top;
    Landing* resume;
    int catches;
    int uncaught;
    uint32_t floor;  // stack of the running unwind funclet: nothing thrown inside may leave it
    Catch active[kCatches];
    Landing landings[kLandings];
};
thread_local EhState* tl_eh_state = nullptr;

namespace {

__attribute__((noinline)) EhState* NewState() {
    // Zero pages until touched; freed when the thread ends (fibers each have their own state).
    static thread_local struct Owned {
        std::vector<EhState*> states;
        ~Owned() {
            for (EhState* s : states) free(s);
        }
    } owned;
    EhState* s = static_cast<EhState*>(calloc(1, sizeof(EhState)));
    if (!s) Fatal("no memory for the exception state");
    s->top = s->landings;
    owned.states.push_back(s);
    tl_eh_state = s;
    return s;
}
inline EhState* State() { return tl_eh_state ? tl_eh_state : NewState(); }

// Calls guest code with the stack at exactly `esp`.
uint32_t Enter(const Ctx* from, uint32_t esp, uint32_t va, uint32_t ecx, uint32_t ebp) {
    Ctx k;
    memset(&k, 0, sizeof(k));
    k.fs_base = from->fs_base;
    k.stack_lo = from->stack_lo;
    k.stack_hi = from->stack_hi;
    k.fpu_cw = from->fpu_cw;
    k.esp = esp;
    k.ecx = ecx;
    k.ebp = ebp;
    Ctx* saved = tl_ctx;
    tl_ctx = &k;
    RecompDispatch(&k, va);
    tl_ctx = saved;
    return k.eax;
}
// A call below `sp` (which is free, together with everything under it).
uint32_t Call(const Ctx* from, uint32_t sp, uint32_t va, std::initializer_list<uint32_t> args, uint32_t ecx = 0,
              uint32_t ebp = 0) {
    uint32_t esp = sp & ~15u;
    for (const uint32_t* a = args.end(); a != args.begin();) esp -= 4, W32(esp, *--a);
    esp -= 4;
    W32(esp, 0xfffffff0u);  // return address; never jumped to
    return Enter(from, esp, va, ecx, ebp);
}
// Free stack below a handler's frame.
uint32_t Below(const Ctx* c) { return c->esp - 256; }

// ---- C++ type data ----
// ThrowInfo {attributes, pmfnUnwind, pForwardCompat, pCatchableTypeArray}; CatchableType {properties, pType,
// mdisp, pdisp, vdisp, size, copyFunction}; TypeDescriptor {vftable, spare, name}.
uint32_t Adjust(uint32_t obj, uint32_t ct) {  // PMD at ct + 8
    int32_t mdisp = int32_t(R32(ct + 8)), pdisp = int32_t(R32(ct + 12)), vdisp = int32_t(R32(ct + 16));
    uint32_t r = obj + uint32_t(mdisp);
    if (pdisp >= 0) r += uint32_t(pdisp) + R32(R32(obj + uint32_t(pdisp)) + uint32_t(vdisp));
    return r;
}
bool IsCpp(uint32_t record) { return R32(record) == kCppCode && R32(record + 16) >= 3 && R32(record + 20) >= kCppMagic; }

// The catchable type of the thrown object that the handler's type accepts, or 0.
uint32_t Match(uint32_t ti, uint32_t handler_type, uint32_t adjectives) {
    uint32_t attributes = R32(ti), cta = R32(ti + 12);
    for (uint32_t i = 0; i < R32(cta); ++i) {
        uint32_t ct = R32(cta + 4 + 4 * i), type = R32(ct + 4);
        if (type != handler_type && strcmp(Str(type + 8), Str(handler_type + 8)) != 0) continue;
        if ((R32(ct) & 4) && !(adjectives & 8)) continue;         // by reference only
        if ((attributes & 3) & ~adjectives) continue;             // catch must keep const/volatile
        return ct;
    }
    return 0;
}

void BuildCatchObject(const Ctx* c, uint32_t dest, uint32_t obj, uint32_t ct, uint32_t adjectives) {
    uint32_t properties = R32(ct), size = R32(ct + 20), copy = R32(ct + 24);
    if (adjectives & 8) {
        W32(dest, Adjust(obj, ct));
    } else if (properties & 1) {  // scalar or pointer
        memmove(Ptr<void>(dest), Ptr<void>(obj), size);
        if (size == 4 && R32(dest)) W32(dest, Adjust(R32(dest), ct));
    } else if (!copy) {
        memmove(Ptr<void>(dest), Ptr<void>(Adjust(obj, ct)), size);
    } else if (properties & 4) {  // virtual base: the constructor takes the most-derived flag
        Call(c, Below(c), copy, {Adjust(obj, ct), 1}, dest);
    } else {
        Call(c, Below(c), copy, {Adjust(obj, ct)}, dest);
    }
}

void DestroyObject(const Ctx* c, const uint32_t record[8]) {
    if (record[0] != kCppCode || !record[6] || !record[7]) return;
    if (uint32_t dtor = R32(record[7] + 4)) Call(c, Below(c), dtor, {}, record[6]);
}
// Pops the innermost catch block and destroys its object unless `live` (being rethrown) or an outer block holds it.
void PopCatch(const Ctx* c, EhState* s, uint32_t live) {
    Catch& top = s->active[--s->catches];
    uint32_t record[8];
    memcpy(record, top.record, sizeof(record));
    if (record[6] == live) return;
    for (int i = 0; i < s->catches; ++i)
        if (s->active[i].record[6] == record[6]) return;
    DestroyObject(c, record);
}
// Is the try block [low, high] of `node` inside this running catch block?
bool Inside(const Catch& k, uint32_t node, int32_t low, int32_t high) {
    return k.node == node && low > k.try_high && high <= k.catch_high;
}
// Catch blocks left for good by a catch in the frame `node`.
void Abandon(const Ctx* c, EhState* s, uint32_t node, int32_t low, int32_t high, uint32_t live) {
    while (s->catches) {
        const Catch& top = s->active[s->catches - 1];
        if (top.node > node || Inside(top, node, low, high)) break;
        PopCatch(c, s, live);
    }
}

// Second pass: every frame below `target` cleans up and leaves the chain.
void GlobalUnwind(const Ctx* c, uint32_t target, uint32_t record, uint32_t context) {
    W32(record + 4, R32(record + 4) | kUnwinding | (target ? 0 : kExitUnwind));
    uint32_t dc = (Below(c) - 16) & ~15u;
    for (uint32_t n; (n = R32(c->fs_base)) != target && n != kChainEnd && n;) {
        Call(c, dc, R32(n + 4), {record, n, context, dc});
        W32(c->fs_base, R32(n));
    }
    W32(record + 4, R32(record + 4) & ~(kUnwinding | kExitUnwind));
}

// ---- C++ frames ----
// Registration {next, handler, state}, ebp = node + 12, the frame's saved esp at node - 4. FuncInfo {magic,
// maxState, pUnwindMap, nTryBlocks, pTryBlockMap, ...}.
void UnwindStates(const Ctx* c, EhState* s, uint32_t node, uint32_t fi, int32_t to) {
    for (int32_t state; (state = int32_t(R32(node + 8))) > to && state >= 0;) {
        if (state >= int32_t(R32(fi + 4))) Fatal("C++ unwind: state %d of %u (frame %08x)", state, R32(fi + 4), node);
        uint32_t entry = R32(fi + 8) + 8 * uint32_t(state), action = R32(entry + 4);
        W32(node + 8, R32(entry));
        if (!action) continue;
        uint32_t saved = s->floor, sp = Below(c);
        s->floor = sp;
        Call(c, sp, action, {}, 0, node + 12);
        s->floor = saved;
    }
}

// Runs the catch block and resumes the frame at the address it returns.
[[noreturn]] void RunCatch(const Ctx* c, EhState* s, uint32_t record, uint32_t node, int32_t low, int32_t high,
                           int32_t catch_high, uint32_t funclet) {
    if (s->catches == kCatches) Fatal("more than %d nested catch blocks", kCatches);
    Catch& k = s->active[s->catches++];
    k.node = node;
    k.try_high = high;
    k.catch_high = catch_high;
    for (int i = 0; i < 8; ++i) k.record[i] = R32(record + 4 * uint32_t(i));
    k.record[1] &= ~(kUnwinding | kExitUnwind);
    const uint32_t saved_esp = R32(node - 4), sp = Below(c);
    Ctx* const saved_ctx = tl_ctx;
    uint32_t next;
    if (_setjmp(k.host) == 0) {
        next = Call(c, sp, funclet, {}, 0, node + 12);
    } else {  // a try inside the catch block has caught: go on in the block, on its own stack
        tl_ctx = saved_ctx;
        next = Enter(c, R32(node - 4), k.next, 0, node + 12);
    }
    PopCatch(c, s, 0);
    W32(node - 4, saved_esp);
    W32(c->fs_base, node);
    if (s->catches && Inside(s->active[s->catches - 1], node, low, high)) {
        Catch& outer = s->active[s->catches - 1];
        outer.next = next;
        _longjmp(outer.host, 1);
    }
    Ctx resume = *c;
    resume.ebp = node + 12;
    resume.esp = saved_esp;
    resume.eax = next;
    RecompEhResume(&resume, node, next);
}

// __CxxFrameHandler(3): cdecl (record, registration, context, dispatcher) with the FuncInfo in eax.
void FrameHandler(Ctx* c) {
    uint32_t record = Arg(c, 0), node = Arg(c, 1), context = Arg(c, 2), fi = c->eax;
    uint32_t magic = R32(fi);
    if (magic < kCppMagic || magic > kCppMagic + 2) Fatal("C++ frame %08x: bad FuncInfo %08x", node, fi);
    EhState* s = State();
    if (R32(record + 4) & (kUnwinding | kExitUnwind)) {
        if (R32(fi + 4)) UnwindStates(c, s, node, fi, -1);
        return Return(c, 1);
    }
    const uint32_t tries = R32(fi + 12);
    const bool cpp = IsCpp(record);
    // /EHs (FuncInfo flag 1): catch(...) does not take SEH exceptions.
    if (!tries || (!cpp && magic >= kCppMagic + 2 && (R32(fi + 32) & 1))) return Return(c, 1);
    const int32_t state = int32_t(R32(node + 8));
    for (uint32_t i = 0; i < tries; ++i) {
        uint32_t tb = R32(fi + 16) + 20 * i;
        int32_t low = int32_t(R32(tb)), high = int32_t(R32(tb + 4)), catch_high = int32_t(R32(tb + 8));
        if (state < low || state > high) continue;
        for (uint32_t j = 0; j < R32(tb + 12); ++j) {
            uint32_t h = R32(tb + 16) + 16 * j;
            uint32_t adjectives = R32(h), type = R32(h + 4), slot = R32(h + 8), funclet = R32(h + 12);
            const bool all = !type || !R8(type + 8);  // catch (...)
            uint32_t ct = 0;
            if (!all && (!cpp || !(ct = Match(R32(record + 28), type, adjectives)))) continue;
            const uint32_t obj = cpp ? R32(record + 24) : 0;
            if (ct && slot) BuildCatchObject(c, node + 12 + slot, obj, ct, adjectives);
            GlobalUnwind(c, node, record, context);
            UnwindStates(c, s, node, fi, low);
            W32(node + 8, uint32_t(high + 1));
            Abandon(c, s, node, low, high, obj);
            if (cpp && s->uncaught > 0) --s->uncaught;
            RunCatch(c, s, record, node, low, high, catch_high, funclet);
        }
    }
    Return(c, 1);
}

// ---- SEH frames ----
// Registration {next, handler, scope table, try level}, ebp = node + 16, saved esp at node - 8, EXCEPTION_POINTERS*
// at node - 4. Records {enclosing level, filter, handler}; no filter: __finally.
void UnwindScopes(const Ctx* c, uint32_t node, uint32_t records, uint32_t none, uint32_t to) {
    for (uint32_t level; (level = R32(node + 12)) != none && level != to;) {
        uint32_t r = records + 12 * level;
        W32(node + 12, R32(r));
        if (!R32(r + 4)) Call(c, Below(c), R32(r + 8), {}, 0, node + 16);
    }
}

void ScopeHandler(Ctx* c, uint32_t record, uint32_t node, uint32_t context, uint32_t records, uint32_t none) {
    if (R32(record + 4) & (kUnwinding | kExitUnwind)) {
        UnwindScopes(c, node, records, none, none);
        return Return(c, 1);
    }
    const uint32_t pointers = (Below(c) - 16) & ~15u;
    W32(pointers, record);
    W32(pointers + 4, context);
    W32(node - 4, pointers);
    for (uint32_t level = R32(node + 12); level != none;) {
        uint32_t r = records + 12 * level, enclosing = R32(r), filter = R32(r + 4), handler = R32(r + 8);
        if (filter) {
            int32_t verdict = int32_t(Call(c, pointers, filter, {}, 0, node + 16));
            if (verdict < 0) return Return(c, 0);  // EXCEPTION_CONTINUE_EXECUTION
            if (verdict > 0) {
                EhState* s = State();
                GlobalUnwind(c, node, record, context);
                Abandon(c, s, node, INT32_MAX, INT32_MAX, IsCpp(record) ? R32(record + 24) : 0);
                UnwindScopes(c, node, records, none, level);
                W32(node + 12, enclosing);
                if (IsCpp(record) && s->uncaught > 0) --s->uncaught;
                W32(c->fs_base, node);
                Ctx resume = *c;
                resume.ebp = node + 16;
                resume.esp = R32(node - 8);
                RecompEhResume(&resume, node, handler);
            }
        }
        level = enclosing;
    }
    Return(c, 1);
}

// _except_handler4_common(cookie*, check_cookie, record, registration, context, dispatcher): the scope table pointer
// is xored with the cookie and starts with four cookie offsets.
void Handler4(Ctx* c) {
    uint32_t node = Arg(c, 3);
    ScopeHandler(c, Arg(c, 2), node, Arg(c, 4), (R32(node + 8) ^ R32(Arg(c, 0))) + 16, 0xfffffffeu);
}
void Handler3(Ctx* c) { ScopeHandler(c, Arg(c, 0), Arg(c, 1), Arg(c, 2), R32(Arg(c, 1) + 8), 0xffffffffu); }

// ---- dispatch ----
bool Code(uint32_t va) {
    return (va >= g_engine_lo && va < g_engine_hi) || (va >= kExtraBase && va < kExtraBase + kExtraReserve);
}
void StackTrace(const Ctx* c) {
    int n = 0;
    for (uint32_t p = (c->esp + 3) & ~3u; p + 4 <= c->stack_hi && n < 40; p += 4) {
        uint32_t v = R32(p);
        if (!Code(v) || !Code(v - 7)) continue;
        // a return address follows call rel32 or call r/m
        if (R8(v - 5) == 0xe8 || R8(v - 6) == 0xff || R8(v - 2) == 0xff || R8(v - 3) == 0xff || R8(v - 7) == 0xff)
            Log("  #%d %08x", n++, v);
    }
}

[[noreturn]] void Uncaught(const Ctx* c, uint32_t record, const char* why) {
    if (IsCpp(record) && R32(record + 28)) {
        uint32_t obj = R32(record + 24), cta = R32(R32(record + 28) + 12);
        Log("%s C++ exception: type %s, object %08x", why, Str(R32(R32(cta + 4) + 4) + 8), obj);
        for (uint32_t i = 0; i < R32(cta); ++i) {
            uint32_t ct = R32(cta + 4 + 4 * i);
            if (strcmp(Str(R32(ct + 4) + 8), ".?AVexception@std@@") != 0) continue;
            uint32_t self = Adjust(obj, ct);
            uint32_t what = Call(c, record - 16, R32(R32(self) + 4), {}, self);
            Log("  what(): %s", what ? Str(what) : "(null)");
        }
    } else {
        Log("%s exception %08x", why, R32(record));
    }
    Log("guest stack:");
    StackTrace(c);
    Fatal("%s exception %08x", why, R32(record));
}

// Walks the fs:[0] chain; returns only when a filter says to continue execution.
void Dispatch(Ctx* c, uint32_t record, uint32_t sp) {
    const uint32_t context = sp - kContextSize, dc = context - 16;
    memset(Ptr<void>(context), 0, kContextSize);
    W32(context, 0x10007);  // CONTEXT_FULL
    W32(context + 0x9c, c->edi);
    W32(context + 0xa0, c->esi);
    W32(context + 0xa4, c->ebx);
    W32(context + 0xb4, c->ebp);
    W32(context + 0xb8, R32(record + 12));
    W32(context + 0xc4, c->esp);
    EhState* s = State();
    for (uint32_t node = R32(c->fs_base); node != kChainEnd && node; node = R32(node)) {
        if (s->floor && node > s->floor) Uncaught(c, record, "terminate: destructor let out an");
        if (Call(c, dc, R32(node + 4), {record, node, context, dc}) == 0) return;
    }
    Uncaught(c, record, "uncaught");
}

// Builds the EXCEPTION_RECORD under the thrower's stack and returns it.
uint32_t NewRecord(const Ctx* c, uint32_t code, uint32_t flags, uint32_t nargs, const uint32_t* args) {
    uint32_t record = (c->esp - 256 - kRecordSize) & ~15u;
    memset(Ptr<void>(record), 0, kRecordSize);
    W32(record, code);
    W32(record + 4, flags);
    W32(record + 12, R32(c->esp));
    if (nargs > 15) nargs = 15;
    W32(record + 16, nargs);
    for (uint32_t i = 0; i < nargs; ++i) W32(record + 20 + 4 * i, args[i]);
    return record;
}

// _CxxThrowException(object, ThrowInfo), stdcall; (0, 0) is `throw;`.
void Throw(Ctx* c) {
    uint32_t obj = Arg(c, 0), ti = Arg(c, 1);
    EhState* s = State();
    uint32_t record;
    if (!obj && !ti) {
        if (!s->catches) Fatal("throw; with no exception being handled (from %08x)", R32(c->esp));
        const uint32_t* r = s->active[s->catches - 1].record;
        record = NewRecord(c, r[0], r[1], r[4], r + 5);
    } else {
        const uint32_t args[3] = {kCppMagic, obj, ti};
        record = NewRecord(c, kCppCode, kNonContinuable, 3, args);
    }
    ++s->uncaught;
    Dispatch(c, record, record);
    Fatal("C++ exception continued (from %08x)", R32(c->esp));
}

// RaiseException(code, flags, count, args), stdcall.
void Raise(Ctx* c) {
    uint32_t code = Arg(c, 0);
    if (code == 0x406d1388u) return Return(c, 0, 4);  // MSVC SetThreadName convention: ignored
    uint32_t record = NewRecord(c, code, Arg(c, 1) & kNonContinuable, Arg(c, 3) ? Arg(c, 2) : 0, Ptr<uint32_t>(Arg(c, 3)));
    if (code == kCppCode) ++State()->uncaught;
    Dispatch(c, record, record);
    Return(c, 0, 4);
}

// RtlUnwind(target frame, target ip, record, return value), stdcall; returns to the caller as on x86.
void Unwind(Ctx* c) {
    uint32_t target = Arg(c, 0), record = Arg(c, 2), value = Arg(c, 3);
    Ctx below = *c;
    if (!record) below.esp = record = NewRecord(c, 0xc0000027u, 0, 0, nullptr);
    GlobalUnwind(&below, target, record, 0);
    Return(c, value, 4);
}

void Uncaughts(Ctx* c) { Return(c, tl_eh_state && tl_eh_state->uncaught > 0); }

const ImportDef kEh[] = {
    {"msvcr90.dll", "_CxxThrowException", Throw},
    {"msvcr90.dll", "__CxxFrameHandler", FrameHandler},
    {"msvcr90.dll", "__CxxFrameHandler3", FrameHandler},
    {"msvcr90.dll", "_except_handler3", Handler3},
    {"msvcr90.dll", "_except_handler4_common", Handler4},
    {"msvcr90.dll", "__uncaught_exception", Uncaughts},
    {"kernel32.dll", "RaiseException", Raise},
    {"kernel32.dll", "RtlUnwind", Unwind},
};
ImportRegistrar g_eh(kEh);

}  // namespace
}  // namespace native

using namespace native;

// Runs at every try-block function entry: a few instructions, no lookup.
extern "C" jmp_buf* RecompEhPrepare(Ctx* ctx, uint32_t node) {
    EhState* s = State();
    Landing* l = s->top;
    while (l != s->landings && l[-1].node <= node) --l;  // frames that have returned
    if (l == s->landings + kLandings) Fatal("more than %d nested try frames", kLandings);
    l->node = node;
    l->guest_ctx = ctx;
    l->host_ctx = tl_ctx;
    s->top = l + 1;
    return &l->host;
}

extern "C" void RecompEhResume(Ctx* ctx, uint32_t node, uint32_t target) {
    EhState* s = State();
    Landing* l = s->top;
    while (l != s->landings && l[-1].node != node) --l;
    if (l == s->landings) Fatal("catch in frame %08x, which has no landing (target %08x)", node, target);
    --l;
    l->target = target;
    s->resume = l;
    s->top = l + 1;
    if (l->guest_ctx != ctx) *l->guest_ctx = *ctx;
    _longjmp(l->host, 1);
}

extern "C" void RecompEhLand(Ctx* ctx, uint32_t) {
    Landing* l = tl_eh_state->resume;
    tl_ctx = l->host_ctx;
    RecompDispatch(ctx, l->target);
}
