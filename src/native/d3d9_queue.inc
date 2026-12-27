// The D3D9 call stream on a worker thread (setting d3d_thread = 1, WITCHERRE_D3D_THREAD): the render thread only
// copies the arguments of the calls that return nothing into a ring in guest memory; the worker runs the usual bridge
// handlers on them, in order, on a stack of its own, so the device sees the same calls with the same data. Every other
// d3d9 call, from any thread, first waits until the ring is empty and then runs where it was made.
// d3d_thread = 2 logs what made the render thread wait; d3d_thread = 3 also checks each frame that the worker ran
// exactly what was issued (hash of every call's arguments and data).

// How many bytes a pointer argument of a call points at.
enum QData : uint8_t { kNone, kBytes, kSized, kCount16, kCount4, kUpVertices, kUpIndices };
struct QPtr { uint8_t arg, kind, size; };  // kBytes: `size` bytes; kSized: arg `size` bytes; kCount16/4: 16 or 4 bytes times arg `size`
struct QSpec { const char* name; uint8_t args; QPtr ptr[2]; };
static const QSpec kQueued[] = {
    {"IDirect3DDevice9::SetRenderState", 3, {}},
    {"IDirect3DDevice9::SetTextureStageState", 4, {}},
    {"IDirect3DDevice9::SetSamplerState", 4, {}},
    {"IDirect3DDevice9::SetTransform", 3, {{2, kBytes, 64}}},
    {"IDirect3DDevice9::MultiplyTransform", 3, {{2, kBytes, 64}}},
    {"IDirect3DDevice9::SetTexture", 3, {}},
    {"IDirect3DDevice9::SetVertexShader", 2, {}},
    {"IDirect3DDevice9::SetPixelShader", 2, {}},
    {"IDirect3DDevice9::SetVertexDeclaration", 2, {}},
    {"IDirect3DDevice9::SetFVF", 2, {}},
    {"IDirect3DDevice9::SetStreamSource", 5, {}},
    {"IDirect3DDevice9::SetStreamSourceFreq", 3, {}},
    {"IDirect3DDevice9::SetIndices", 2, {}},
    {"IDirect3DDevice9::DrawPrimitive", 4, {}},
    {"IDirect3DDevice9::DrawIndexedPrimitive", 7, {}},
    {"IDirect3DDevice9::DrawPrimitiveUP", 5, {{3, kUpVertices, 0}}},
    {"IDirect3DDevice9::DrawIndexedPrimitiveUP", 9, {{5, kUpIndices, 0}, {7, kUpVertices, 0}}},
    {"IDirect3DDevice9::SetVertexShaderConstantF", 4, {{2, kCount16, 3}}},
    {"IDirect3DDevice9::SetVertexShaderConstantI", 4, {{2, kCount16, 3}}},
    {"IDirect3DDevice9::SetVertexShaderConstantB", 4, {{2, kCount4, 3}}},
    {"IDirect3DDevice9::SetPixelShaderConstantF", 4, {{2, kCount16, 3}}},
    {"IDirect3DDevice9::SetPixelShaderConstantI", 4, {{2, kCount16, 3}}},
    {"IDirect3DDevice9::SetPixelShaderConstantB", 4, {{2, kCount4, 3}}},
    {"IDirect3DDevice9::SetViewport", 2, {{1, kBytes, 24}}},
    {"IDirect3DDevice9::SetScissorRect", 2, {{1, kBytes, 16}}},
    {"IDirect3DDevice9::SetMaterial", 2, {{1, kBytes, 68}}},
    {"IDirect3DDevice9::SetLight", 3, {{2, kBytes, 104}}},
    {"IDirect3DDevice9::LightEnable", 3, {}},
    {"IDirect3DDevice9::SetClipPlane", 3, {{2, kBytes, 16}}},
    {"IDirect3DDevice9::Clear", 7, {{2, kCount16, 1}}},
    {"IDirect3DDevice9::BeginScene", 1, {}},
    {"IDirect3DDevice9::EndScene", 1, {}},
    {"IDirect3DDevice9::SetRenderTarget", 3, {}},
    {"IDirect3DDevice9::SetDepthStencilSurface", 2, {}},
    {"IDirect3DDevice9::StretchRect", 6, {{2, kBytes, 16}, {4, kBytes, 16}}},
    {"IDirect3DDevice9::ColorFill", 4, {{2, kBytes, 16}}},
    {"IDirect3DStateBlock9::Apply", 1, {}},
    {"IDirect3DStateBlock9::Capture", 1, {}},
    {"IDirect3DQuery9::Issue", 2, {}},
    // Queued by their hooks only (see below): a buffer unlock is replayed as lock + copy + unlock of
    // (buffer, offset, size, flags, data); a release only when it drops the last reference.
    {"IDirect3DVertexBuffer9::Unlock", 5, {{4, kSized, 2}}},
    {"IDirect3DIndexBuffer9::Unlock", 5, {{4, kSized, 2}}},
    {"IDirect3DSurface9::Release", 1, {}},
    {"IDirect3DTexture9::Release", 1, {}},
    {"IDirect3DCubeTexture9::Release", 1, {}},
    {"IDirect3DVolumeTexture9::Release", 1, {}},
    {"IDirect3DVertexBuffer9::Release", 1, {}},
    {"IDirect3DIndexBuffer9::Release", 1, {}},
    {"IDirect3DStateBlock9::Release", 1, {}},
    {"IDirect3DQuery9::Release", 1, {}},
    {"IDirect3DVertexShader9::Release", 1, {}},
    {"IDirect3DPixelShader9::Release", 1, {}},
    {"IDirect3DVertexDeclaration9::Release", 1, {}},
};

constexpr uint32_t kRingSize = 1u << 20;  // small enough to stay in the last-level cache
constexpr uint32_t kWakeBytes = kRingSize / 256;  // larger: the render thread waits longer; smaller: more wake-ups
constexpr size_t kQSlots = 512;
// `hook` sees the render thread's call first and may answer it (true); `replay` is what the worker runs for a record.
struct QSlot { ImportFn fn, replay; const QSpec* spec; bool (*hook)(Ctx*, uint32_t); const char* name; bool free_thread, hook_only; std::atomic<uint32_t> waits; uint64_t wait_ns; };
QSlot g_qs[kQSlots];
int g_q_mode = 0;
std::atomic<uintptr_t> g_q_worker{0};  // the worker's own device calls (from d3dx) run directly
uint32_t g_ring = 0;
alignas(64) std::atomic<uint64_t> g_q_head{0};  // bytes published by the render thread
alignas(64) std::atomic<uint64_t> g_q_tail{0};  // bytes the worker is done with
alignas(64) std::atomic<uint32_t> g_q_sleep{0};  // the worker waits on this futex
std::atomic<uintptr_t> g_q_producer{0};  // ThreadSelf() of the thread that records
uint64_t g_q_tail_seen = 0, g_q_wakes = 0;  // the render thread's copy of g_q_tail
uint64_t g_q_waited_ns = 0;  // wall time the render thread spent waiting
uint64_t g_q_hash_in, g_q_hash_out;  // d3d_thread = 3
void FxStart();                      // d3dx_queue.inc

inline void QPause() {
#if defined(__x86_64__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    __asm__ volatile("yield");
#endif
}

void QWake() {
    if (!g_q_sleep.exchange(0)) return;
    ++g_q_wakes;
    syscall(SYS_futex, &g_q_sleep, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
}

// Waits until the worker has done everything up to byte `upto`.
void QWait(uint64_t upto) {
    if (g_q_tail.load(std::memory_order_acquire) >= upto) return;
    std::atomic_thread_fence(std::memory_order_seq_cst);  // the worker sees the new head or this sees it asleep
    QWake();
    const auto t0 = std::chrono::steady_clock::now();
    MainWait wait(kWaitQueue);
    for (uint32_t i = 0; g_q_tail.load(std::memory_order_acquire) < upto; ++i) {
        if (i < 200) QPause();
        else {  // sleep: spinning here costs as much CPU time as doing the work on this thread
            const timespec t{0, 20000};
            nanosleep(&t, nullptr);
        }
    }
    g_q_waited_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
}

uint64_t QHash(uint64_t h, const void* p, uint32_t n) {
    for (const uint8_t* b = static_cast<const uint8_t*>(p); n--; ++b) h = (h ^ *b) * 0x100000001b3ull;
    return h;
}

uint32_t QDataSize(const QPtr& p, const uint32_t* a, int n_ptr) {
    switch (p.kind) {
        case kBytes: return p.size;
        case kSized: return a[p.size];
        case kCount16: return 16 * a[p.size];
        case kCount4: return 4 * a[p.size];
        case kUpIndices:
        case kUpVertices: {
            const uint32_t type = a[1], prims = a[n_ptr == 2 ? 4 : 2];
            const uint32_t verts = type == D3DPT_POINTLIST ? prims : type == D3DPT_LINELIST ? 2 * prims : type == D3DPT_LINESTRIP ? prims + 1
                                   : type == D3DPT_TRIANGLELIST ? 3 * prims : prims + 2;
            if (p.kind == kUpIndices) return verts * (a[6] == D3DFMT_INDEX32 ? 4 : 2);
            if (n_ptr == 2) return (a[2] + a[3]) * a[8];  // indexed: MinVertexIndex + NumVertices, stride
            return verts * a[4];
        }
        default: return 0;
    }
}

// Record in the ring: {slot, bytes} then a guest stack as the handler expects it: {return address, args} then the data.
struct QHead { uint32_t slot, size; };

// Records a call of `slot` with arguments `a` (rewritten to point at the copied data); false: too big for the ring.
bool QPush(uint32_t slot, const QSpec& s, uint32_t* a, uint32_t ret) {
    uint32_t len[2] = {0, 0}, data = 0;
    const int n_ptr = s.ptr[1].kind ? 2 : s.ptr[0].kind ? 1 : 0;
    for (int k = 0; k < n_ptr; ++k) {
        len[k] = a[s.ptr[k].arg] ? QDataSize(s.ptr[k], a, n_ptr) : 0;
        data += (len[k] + 15) & ~15u;
    }
    const uint32_t fixed = (uint32_t(sizeof(QHead)) + 4 + 4 * s.args + 15) & ~15u;
    const uint32_t size = fixed + data;
    if (size > kRingSize / 4) return false;
    uint64_t head = g_q_head.load(std::memory_order_relaxed);
    const uint32_t at = uint32_t(head % kRingSize);
    const uint32_t skip = at + size > kRingSize ? kRingSize - at : 0;  // records do not wrap
    if (head + skip + size - g_q_tail_seen > kRingSize) {  // look at the worker's line only when the ring seems full
        QWait(head + skip + size - kRingSize);
        g_q_tail_seen = g_q_tail.load(std::memory_order_acquire);
    }
    if (skip) {
        QHead wrap{~0u, skip};
        memcpy(Ptr<void>(g_ring + at), &wrap, sizeof wrap);
        head += skip;
    }
    const uint32_t rec = g_ring + uint32_t(head % kRingSize);
    QHead h{slot, size};
    memcpy(Ptr<void>(rec), &h, sizeof h);
    uint32_t to = rec + fixed;
    for (int k = 0; k < n_ptr; ++k) {
        if (!len[k]) continue;
        uint8_t* dst = Ptr<uint8_t>(to);
        const uint8_t* src = Ptr<uint8_t>(a[s.ptr[k].arg]);
        if (len[k] <= 256 && !(len[k] & 15))  // constants and matrices: no libc call
            for (uint32_t i = 0; i < len[k]; i += 16) __builtin_memcpy(dst + i, src + i, 16);
        else
            memcpy(dst, src, len[k]);
        a[s.ptr[k].arg] = to;
        to += (len[k] + 15) & ~15u;
    }
    uint32_t* stack = Ptr<uint32_t>(rec + sizeof(QHead));
    stack[0] = ret;
    for (int i = 0; i < s.args; ++i) stack[1 + i] = a[i];  // memcpy here was a libc call per record
    if (g_q_mode == 3) {
        g_q_hash_in = QHash(g_q_hash_in, &slot, 4);
        for (int i = 0; i < s.args; ++i)
            if (!(n_ptr && s.ptr[0].arg == i) && !(n_ptr == 2 && s.ptr[1].arg == i)) g_q_hash_in = QHash(g_q_hash_in, &a[i], 4);
        for (int k = 0; k < n_ptr; ++k)
            if (len[k]) g_q_hash_in = QHash(g_q_hash_in, Ptr<void>(a[s.ptr[k].arg]), len[k]);
    }
    g_q_head.store(head + size, std::memory_order_release);
    // A sleeping worker is woken for a batch, not for each call; a smaller rest waits for QWait or the timeout.
    if (g_q_sleep.load(std::memory_order_relaxed) && head + size - g_q_tail.load(std::memory_order_relaxed) >= kWakeBytes) QWake();
    return true;
}

void QDrain() { QWait(g_q_head.load(std::memory_order_acquire)); }

// ---- hooks: calls the render thread answers without waiting (render thread only) ----
// The state its Get* calls ask for, as of the calls issued so far. Render targets and depth stencils are never part of
// a state block; the viewport may be.
struct QBound { bool known = false; uint32_t guest = 0; };
QBound g_sh_rt[4], g_sh_ds;
bool g_sh_vp_known = false, g_sh_recording = false;
uint32_t g_sh_vp[6];
std::atomic<bool> g_sh_stale{false};  // another thread changed what the shadows hold
std::vector<uint32_t> g_q_released;  // wrappers whose last release is still in the ring
uint64_t g_q_released_upto = 0;

std::set<const void*> g_q_implicit;  // the back buffer and the automatic depth buffer: the device owns them

// After CreateDevice and Reset (the ring is empty, nothing but the device's own surfaces is bound yet).
void QFindImplicit(IDirect3DDevice9* dev) {
    g_q_implicit.clear();
    IDirect3DSurface9* s = nullptr;
    if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &s)) && s) { g_q_implicit.insert(s); s->Release(); }
    s = nullptr;
    if (SUCCEEDED(dev->GetDepthStencilSurface(&s)) && s) { g_q_implicit.insert(s); s->Release(); }
}

struct QIssued { uint64_t upto; bool end; };
std::unordered_map<uint32_t, QIssued> g_q_issued;  // the last Issue of each query (QOnGetData); render thread only

void QForgetState() {
    g_q_issued.clear();
    for (QBound& b : g_sh_rt) b.known = false;
    g_sh_ds.known = g_sh_vp_known = false;
}

bool QOnSetRenderTarget(Ctx* c, uint32_t) {
    const uint32_t index = Arg(c, 1), surface = Arg(c, 2);
    if (index >= 4) return false;
    g_sh_rt[index] = {true, surface};
    if (index) return false;
    // Target 0 resets the viewport. A 32x32 one may be swapped for another surface (ShadowColorTarget): ask then.
    D3DSURFACE_DESC d{};
    auto* s = surface ? Unwrap<IDirect3DSurface9>(surface) : nullptr;
    g_sh_vp_known = false;
    if (!s || FAILED(s->GetDesc(&d))) g_sh_rt[0].known = false;
    else if (d.Width == 32 && d.Height == 32) g_sh_rt[0].known = false;
    else {
        const uint32_t vp[6] = {0, 0, d.Width, d.Height, 0, 0x3f800000};
        memcpy(g_sh_vp, vp, sizeof vp);
        g_sh_vp_known = true;
    }
    return false;
}
bool QOnSetDepthStencil(Ctx* c, uint32_t) { g_sh_ds = {true, Arg(c, 1)}; return false; }
bool QOnSetViewport(Ctx* c, uint32_t) {
    g_sh_vp_known = !g_sh_recording && Arg(c, 1);
    if (g_sh_vp_known) memcpy(g_sh_vp, Ptr<void>(Arg(c, 1)), sizeof g_sh_vp);
    return false;
}
bool QOnApply(Ctx*, uint32_t) { g_sh_vp_known = false; return false; }
bool QOnReset(Ctx*, uint32_t) { QForgetState(); return false; }
bool QOnBeginStateBlock(Ctx*, uint32_t) { g_sh_recording = true; return false; }
bool QOnEndStateBlock(Ctx*, uint32_t) { g_sh_recording = false; g_sh_vp_known = false; return false; }

bool QOnGetViewport(Ctx* c, uint32_t slot) {
    const uint32_t out = Arg(c, 1);
    if (g_sh_vp_known && out) {
        memcpy(Ptr<void>(out), g_sh_vp, sizeof g_sh_vp);
        Return(c, D3D_OK, 2);
        return true;
    }
    g_qs[slot].waits.fetch_add(1, std::memory_order_relaxed);
    QDrain();
    g_qs[slot].fn(c);
    g_sh_vp_known = out && SUCCEEDED(HRESULT(c->eax));
    if (g_sh_vp_known) memcpy(g_sh_vp, Ptr<void>(out), sizeof g_sh_vp);
    return true;
}
bool QGetBound(Ctx* c, uint32_t slot, QBound& b, uint32_t out, int args) {
    if (b.known && out && (!b.guest || g_hosts.Get(R32(b.guest + 4)))) {
        if (b.guest) Host<IDirect3DSurface9>(b.guest)->AddRef();
        W32(out, b.guest);
        Return(c, b.guest ? D3D_OK : D3DERR_NOTFOUND, args);
        return true;
    }
    g_qs[slot].waits.fetch_add(1, std::memory_order_relaxed);
    QDrain();
    g_qs[slot].fn(c);
    b = {out != 0, out ? R32(out) : 0};
    return true;
}
bool QOnGetRenderTarget(Ctx* c, uint32_t slot) {
    const uint32_t index = Arg(c, 1);
    return index < 4 && QGetBound(c, slot, g_sh_rt[index], Arg(c, 2), 3);
}
bool QOnGetDepthStencil(Ctx* c, uint32_t slot) { return QGetBound(c, slot, g_sh_ds, Arg(c, 1), 2); }

// A release that is not the last one is a plain atomic count: done here. The last one (it destroys the object, which
// queued calls may still use) goes into the stream; the count it returns is then 0.
bool QOnRelease(Ctx* c, uint32_t slot) {
    uint32_t g = Arg(c, 0);
    if (g_q_tail.load(std::memory_order_acquire) >= g_q_released_upto) g_q_released.clear();
    for (uint32_t r : g_q_released)
        if (r == g) {  // released again before the worker got there (too often, or re-acquired meanwhile): catch up
            QDrain();
            g_q_released.clear();
            break;
        }
    IUnknown* host = static_cast<IUnknown*>(g_hosts.Get(R32(g + 4)));
    if (!host) { Return(c, 0, 1); return true; }
    host->AddRef();
    const ULONG count = host->Release();
    // Releasing the device's own surfaces destroys nothing, also at 0: done here, the wrapper stays.
    if (g_q_implicit.count(host)) {
        Return(c, count ? host->Release() : 0, 1);
        return true;
    }
    if (count >= 2) {
        const ULONG r = host->Release();
        if (!r) {  // the worker dropped the other reference meanwhile
            QDrain();
            ForgetResource(host);
            Forget(g);
        }
        Return(c, r, 1);
        return true;
    }
    for (QBound& b : g_sh_rt)
        if (b.guest == g) b.known = false;
    if (g_sh_ds.guest == g) g_sh_ds.known = false;
    QPush(slot, *g_qs[slot].spec, &g, R32(c->esp));
    g_q_released.push_back(g);
    g_q_released_upto = g_q_head.load(std::memory_order_relaxed);
    Return(c, 0, 1);
    return true;
}

// GetData drains the whole ring, although the query it asks about was mostly issued a frame ago. Once the worker has
// passed that Issue(END) the result can be read beside it: without D3DGETDATA_FLUSH DXVK only reads this query's own
// state, no device call. A ready result is what the drained call would return; "not ready" takes the old way.
bool QOnIssue(Ctx* c, uint32_t slot) {
    uint32_t a[2] = {Arg(c, 0), Arg(c, 1)};
    const bool end = a[1] & D3DISSUE_END;
    QPush(slot, *g_qs[slot].spec, a, R32(c->esp));  // two words: always fits
    g_q_issued[a[0]] = {g_q_head.load(std::memory_order_relaxed), end};
    Return(c, D3D_OK, 2);
    return true;
}
bool QOnCreateQuery(Ctx*, uint32_t) { g_q_issued.clear(); return false; }  // a wrapper address may be reused
bool QOnGetData(Ctx* c, uint32_t) {
    static const bool direct = SettingInt("query_direct", 1) != 0;
    const auto it = g_q_issued.find(Arg(c, 0));
    if (!direct || it == g_q_issued.end() || !it->second.end) return false;
    auto* q = Host<IDirect3DQuery9>(Arg(c, 0));
    if (q->GetType() != D3DQUERYTYPE_OCCLUSION) return false;
    // Where the game is told "not ready" as it is (Android), that needs no drained ring either: phones answer so about
    // four times a frame. Every 64th in a row goes the old way, whose flush ends a loop that waits for the result.
    static const bool honest = OcclusionHonest();
    static uint32_t misses = 0;
    auto not_ready = [&] {
        if (!honest || (++misses & 63) == 0) return false;
        g_occ_pending.fetch_add(1, std::memory_order_relaxed);
        g_occ_pending_total.fetch_add(1, std::memory_order_relaxed);
        Return(c, S_FALSE, 4);
        return true;
    };
    // Not replayed yet: whether it gets a made-up answer (QueryIssued) is not known then.
    if (g_q_tail.load(std::memory_order_acquire) < it->second.upto) return !SkipOcclusionPass() && not_ready();
    const uint32_t out = Arg(c, 1), size = Arg(c, 2);
    if (!out || size < 4) return false;
    std::lock_guard<std::mutex> lock(g_query_mutex);
    QueryState& st = g_queries[q];
    if (st.faked) W32(out, 1000u);
    else if (HRESULT r = q->GetData(Ptr<void>(out), size, 0); r != S_OK) return r == S_FALSE && not_ready();
    else st.last = R32(out);
    misses = 0;
    Return(c, D3D_OK, 4);
    return true;
}

// Buffer locks that only write (DISCARD / NOOVERWRITE): the guest writes its shadow; the unlock puts a copy of the
// locked range into the stream and the worker does the host lock. Other locks read the buffer: they wait.
struct QLock { uint32_t offset, size, flags; };
std::map<void*, QLock> g_q_locks;  // open ones; render thread only
std::map<uint32_t, uint32_t> g_q_sync_locks;  // d3d_thread = 2: flags of the locks that waited -> count
constexpr uint32_t kMaxAsyncLock = kRingSize / 8;

template <typename T, typename Desc>
bool QOnLock(Ctx* c, uint32_t) {
    auto* b = Host<T>(Arg(c, 0));
    const uint32_t offset = Arg(c, 1), out = Arg(c, 3), flags = Arg(c, 4);
    uint32_t size = Arg(c, 2);
    Desc d{};
    b->GetDesc(&d);
    if (!size && offset < d.Size) size = d.Size - offset;
    if (!(flags & (D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE)) || (flags & D3DLOCK_READONLY) || !out || offset >= d.Size ||
        size > d.Size - offset || size > kMaxAsyncLock) {
        if (g_q_mode == 2) ++g_q_sync_locks[flags];
        return false;
    }
    W32(out, ShadowLock(b, 0, nullptr, size, flags, d.Size - offset));
    g_q_locks[b] = {offset, size, flags};
    Return(c, D3D_OK, 5);
    return true;
}
template <typename T>
bool QOnUnlock(Ctx* c, uint32_t slot) {
    const uint32_t g = Arg(c, 0);
    auto it = g_q_locks.find(Host<T>(g));
    if (it == g_q_locks.end()) return false;
    uint32_t guest;
    {
        std::lock_guard<std::recursive_mutex> lock(g_mutex);
        Shadow& s = g_shadows[{it->first, 0}];
        guest = s.guest;
        s.locked = false;
        s.used = std::chrono::steady_clock::now();
    }
    uint32_t a[5] = {g, it->second.offset, it->second.size, it->second.flags, guest};
    g_q_locks.erase(it);
    QPush(slot, *g_qs[slot].spec, a, R32(c->esp));  // fits: at most kMaxAsyncLock
    Return(c, D3D_OK, 1);
    return true;
}
template <typename T>
void QReplayUnlock(Ctx* c) {
    auto* b = Host<T>(Arg(c, 0));
    void* p = nullptr;
    if (SUCCEEDED(b->Lock(Arg(c, 1), Arg(c, 2), &p, Arg(c, 3)))) {
        ShadowCopy(p, Ptr<void>(Arg(c, 4)), Arg(c, 2));
        b->Unlock();
    } else {
        Log("d3d queue: buffer lock %u+%u flags %x failed", Arg(c, 1), Arg(c, 2), Arg(c, 3));
    }
}

void QWorker() {
    ProfileThisThread();
    g_q_worker.store(ThreadSelf());
    ::PinToBigCores("d3d-queue");
    PerfHintAddThread(int(gettid()));  // every frame waits for it
    pthread_setname_np(pthread_self(), "d3d-queue");
    static Ctx ctx;
    uint64_t tail = 0;
    for (;;) {
        if (g_q_head.load(std::memory_order_acquire) == tail) {
            // No spinning: it cost more than the wake-ups, which kWakeBytes keeps few.
            g_q_sleep.store(1);
            if (g_q_head.load() == tail) {
                const timespec ts{0, 20000000};
                syscall(SYS_futex, &g_q_sleep, FUTEX_WAIT_PRIVATE, 1, &ts, nullptr, 0);
            }
            g_q_sleep.store(0);
            continue;
        }
        const uint32_t rec = g_ring + uint32_t(tail % kRingSize);
        QHead h;
        memcpy(&h, Ptr<void>(rec), sizeof h);
        if (h.slot != ~0u) {
            const QSlot& q = g_qs[h.slot];
            ctx.esp = rec + uint32_t(sizeof(QHead));
            if (g_q_mode == 3) {
                const QSpec& s = *q.spec;
                const int n_ptr = s.ptr[1].kind ? 2 : s.ptr[0].kind ? 1 : 0;
                uint32_t a[10];
                for (int i = 0; i < s.args; ++i) a[i] = Arg(&ctx, i);
                g_q_hash_out = QHash(g_q_hash_out, &h.slot, 4);
                for (int i = 0; i < s.args; ++i)
                    if (!(n_ptr && s.ptr[0].arg == i) && !(n_ptr == 2 && s.ptr[1].arg == i)) g_q_hash_out = QHash(g_q_hash_out, &a[i], 4);
                for (int k = 0; k < n_ptr; ++k)
                    if (a[s.ptr[k].arg]) g_q_hash_out = QHash(g_q_hash_out, Ptr<void>(a[s.ptr[k].arg]), QDataSize(s.ptr[k], a, n_ptr));
            }
            q.replay(&ctx);
        }
        tail += h.size;
        g_q_tail.store(tail, std::memory_order_release);
    }
}

// Called after a Present.
void QPresented() {
    static uint64_t frames = 0, checked = 0, bad = 0;
    static auto last = std::chrono::steady_clock::now();
    ++frames;
    if (g_q_mode == 3) {  // the ring is empty here
        ++checked;
        bad += g_q_hash_in != g_q_hash_out;
    }
    if (g_q_mode < 2 || std::chrono::steady_clock::now() - last < std::chrono::seconds(10)) return;
    last = std::chrono::steady_clock::now();
    std::string line;
    for (QSlot& q : g_qs)
        if (uint32_t n = q.waits.exchange(0)) {
            line += " " + std::string(q.name + 6) + " " + std::to_string(double(n) / double(frames)).substr(0, 6) + " (" +
                    std::to_string(q.wait_ns / 1e6 / double(frames)).substr(0, 4) + " ms)";
            q.wait_ns = 0;
        }
    for (auto& [flags, n] : g_q_sync_locks) line += " lock-flags-" + std::to_string(flags) + " " + std::to_string(double(n) / double(frames)).substr(0, 6);
    g_q_sync_locks.clear();
    Log("d3d queue: waits per frame:%s; waited %.2f ms, %.0f wakes a frame", line.c_str(), g_q_waited_ns / 1e6 / double(frames),
        g_q_wakes / double(frames));
    g_q_wakes = 0;
    g_q_waited_ns = 0;
    if (g_q_mode == 3) Log("d3d queue: %llu frames checked, %llu differ, hash %016llx", (unsigned long long)checked, (unsigned long long)bad, (unsigned long long)g_q_hash_out);
    frames = 0;
}

template <size_t N> void QCall(Ctx* c) {
    QSlot& q = g_qs[N];
    const uintptr_t self = ThreadSelf();
    if (!g_q_mode || self == g_q_worker.load(std::memory_order_relaxed)) { q.fn(c); return; }
    if (g_q_producer.load(std::memory_order_relaxed) == self) {
        if (g_sh_stale.load(std::memory_order_relaxed) && g_sh_stale.exchange(false)) QForgetState();
        if (q.hook && q.hook(c, N)) return;
        if (q.spec && !q.hook_only) {
            uint32_t args[10];
            for (int i = 0; i < q.spec->args; ++i) args[i] = Arg(c, i);
            if (QPush(N, *q.spec, args, R32(c->esp))) {
                Return(c, D3D_OK, q.spec->args);
                return;
            }
        }
    } else if (q.hook == QOnSetRenderTarget || q.hook == QOnSetDepthStencil || q.hook == QOnSetViewport || q.hook == QOnApply || q.hook == QOnReset || q.hook == QOnIssue || q.hook == QOnCreateQuery) {
        g_sh_stale.store(true);  // the shadows are the render thread's: it drops them itself
    }
    if (q.free_thread) { q.fn(c); return; }
    const uint64_t head = g_q_head.load(std::memory_order_acquire);
    if (g_q_tail.load(std::memory_order_acquire) < head) {
        q.waits.fetch_add(1, std::memory_order_relaxed);
        const uint64_t before = g_q_waited_ns;
        QWait(head);
        q.wait_ns += g_q_waited_ns - before;
    }
    const uint32_t self_arg = Arg(c, 0), created = strstr(q.name, "::CreateDevice") ? Arg(c, 6) : 0;  // read before the handler pops them
    const bool present = !strcmp(q.name + strlen(q.name) - 9, "::Present");
    q.fn(c);
    if (present) QPresented();
    else if (!strcmp(q.name, "IDirect3D9::CreateDevice") && SUCCEEDED(HRESULT(c->eax)) && created && R32(created)) {
        // The device's thread is the one that records, for good: the ring takes one producer, and a loading or video
        // thread that presents now and then has its calls run directly (after the ring is empty).
        g_q_producer.store(self);
        QFindImplicit(Host<IDirect3DDevice9>(R32(created)));
    }
    else if (!strcmp(q.name, "IDirect3DDevice9::Reset") && SUCCEEDED(HRESULT(c->eax))) QFindImplicit(Host<IDirect3DDevice9>(self_arg));
}
template <size_t... N> constexpr std::array<ImportFn, sizeof...(N)> QTable(std::index_sequence<N...>) {
    return {&QCall<N>...};
}
constexpr std::array<ImportFn, kQSlots> g_q_calls = QTable(std::make_index_sequence<kQSlots>());

size_t g_q_used = 0;  // bridge methods wrapped, also those that did not fit (QStart reports them)

// Puts the queue in front of a bridge method.
ImportFn QWrap(const char* name, ImportFn fn) {
    const size_t used = g_q_used++;
    if (used >= kQSlots - 16) return fn;  // the last 16 are the effect layer's
    QSlot& q = g_qs[used];
    q.fn = q.replay = fn;
    q.name = name;
    for (const QSpec& s : kQueued)
        if (!strcmp(s.name, name)) q.spec = &s;
    static const struct { const char* name; bool (*hook)(Ctx*, uint32_t); ImportFn replay; } hooks[] = {
        {"IDirect3DQuery9::Issue", QOnIssue, nullptr},
        {"IDirect3DQuery9::GetData", QOnGetData, nullptr},
        {"IDirect3DDevice9::CreateQuery", QOnCreateQuery, nullptr},
        {"IDirect3DDevice9::SetRenderTarget", QOnSetRenderTarget, nullptr},
        {"IDirect3DDevice9::SetDepthStencilSurface", QOnSetDepthStencil, nullptr},
        {"IDirect3DDevice9::SetViewport", QOnSetViewport, nullptr},
        {"IDirect3DDevice9::Reset", QOnReset, nullptr},
        {"IDirect3DDevice9::BeginStateBlock", QOnBeginStateBlock, nullptr},
        {"IDirect3DDevice9::EndStateBlock", QOnEndStateBlock, nullptr},
        {"IDirect3DStateBlock9::Apply", QOnApply, nullptr},
        {"IDirect3DDevice9::GetViewport", QOnGetViewport, nullptr},
        {"IDirect3DDevice9::GetRenderTarget", QOnGetRenderTarget, nullptr},
        {"IDirect3DDevice9::GetDepthStencilSurface", QOnGetDepthStencil, nullptr},
        {"IDirect3DVertexBuffer9::Lock", QOnLock<IDirect3DVertexBuffer9, D3DVERTEXBUFFER_DESC>, nullptr},
        {"IDirect3DIndexBuffer9::Lock", QOnLock<IDirect3DIndexBuffer9, D3DINDEXBUFFER_DESC>, nullptr},
        {"IDirect3DVertexBuffer9::Unlock", QOnUnlock<IDirect3DVertexBuffer9>, QReplayUnlock<IDirect3DVertexBuffer9>},
        {"IDirect3DIndexBuffer9::Unlock", QOnUnlock<IDirect3DIndexBuffer9>, QReplayUnlock<IDirect3DIndexBuffer9>},
    };
    for (const auto& h : hooks)
        if (!strcmp(h.name, name)) {
            q.hook = h.hook;
            if (h.replay) q.replay = h.replay;
        }
    if (q.spec && strstr(name, "::Release")) q.hook = QOnRelease;
    q.hook_only = q.hook == QOnRelease || strstr(name, "::Unlock");
    // These touch no device state: no need to wait (TestCooperativeLevel answers from the bridge itself).
    q.free_thread = !strcmp(name, "IDirect3DDevice9::TestCooperativeLevel") || strstr(name, "::AddRef") || strstr(name, "Desc") ||
                    !strcmp(name, "IDirect3DTexture9::GetSurfaceLevel");
    return g_q_calls[used];
}

void QStart() {
    if (g_q_used > kQSlots - 16) Fatal("d3d9: kQSlots is %zu, it has to be at least %zu", kQSlots, g_q_used + 16);
    g_q_mode = SettingInt("d3d_thread", 1);
    if (!g_q_mode) return;
    g_ring = HeapAlloc(kRingSize);
    if (!g_ring) Fatal("d3d9: no memory for the call queue");
    std::thread(QWorker).detach();
    Log("d3d9: calls run on a second thread (d3d_thread = %d)", g_q_mode);
}
