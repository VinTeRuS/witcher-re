#include <time.h>
#include <sys/resource.h>
#include <sys/stat.h>
// D3D9 for the native host: the engine's COM calls are forwarded to DXVK (D3D9 on Vulkan, built natively).
//
// Guest objects are 16-byte blocks in guest memory: [0] guest vtable (thunk addresses), [4] index of the host
// object. Method handlers are generated from d3d9.h (tools/gen_d3d9_bridge.py -> d3d9_gen.inc); this file holds the
// object table and the methods whose arguments need conversion: structures with window handles (present
// parameters) and Lock/Unlock, where the host's mapped pointer lies outside guest memory and a guest shadow buffer
// is copied in and out.
#include <SDL2/SDL.h>
#include <d3d9.h>

#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <jni.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "dxt.h"
#include "dxt_astc.h"
#include "dxt_mips.h"
#include "dxt_mips_fast.h"
#include "win.h"

void PinToBigCores(const char* helper);  // main.cpp
void PinDxvkThreads();  // main.cpp
void FollowCpuLimits();  // main.cpp
namespace native {

SDL_Window* g_sdl_window = nullptr;
extern std::atomic<int> g_fps_limit;  // main.cpp
uint32_t HostWindow();
void SendWindowSize();  // user32.cpp
void ClientSize(int* w, int* h);     // user32.cpp
bool PresentRect(int* x, int* y, int* w, int* h);  // user32.cpp
void SetClientSize(int w, int h);

void VulkanDriverCrashed();  // vulkan_driver.cpp

namespace {

struct MethodDef {
    const char* name;
    ImportFn fn;
};
struct InterfaceDef {
    const char* name;
    const MethodDef* methods;
    size_t count;
};

std::recursive_mutex g_mutex;
// index -> host object, read without a lock by every bridged call: fixed chunks that never move, appended to
// under g_mutex.
class HostTable {
public:
    void* Get(uint32_t i) const {
        return chunks_[i >> kBits].load(std::memory_order_acquire)[i & kMask].load(std::memory_order_acquire);
    }
    void Set(uint32_t i, void* p) {
        chunks_[i >> kBits].load(std::memory_order_relaxed)[i & kMask].store(p, std::memory_order_release);
    }
    // True when i names a slot that was ever handed out (a guest "object" that is no wrapper of ours has garbage there).
    bool Valid(uint32_t i) const {
        return i < size_ && chunks_[i >> kBits].load(std::memory_order_acquire) != nullptr;
    }
    uint32_t Append(void* p) {
        uint32_t i = size_;
        if ((i >> kBits) >= kChunks) Fatal("d3d9: too many objects");
        if (!chunks_[i >> kBits].load(std::memory_order_relaxed)) {
            chunks_[i >> kBits].store(new std::atomic<void*>[kMask + 1](), std::memory_order_release);
        }
        Set(i, p);
        ++size_;
        return i;
    }

private:
    static constexpr uint32_t kBits = 14, kMask = (1u << kBits) - 1, kChunks = 4096;
    std::atomic<std::atomic<void*>*> chunks_[kChunks] = {};
    uint32_t size_ = 0;
};
HostTable g_hosts;
// host object -> guest object. Child surfaces die with their texture without a Release through the bridge, so an
// entry can be stale: a new object at the same address with another interface must not reuse it.
std::unordered_map<void*, uint32_t> g_guest_of;
std::map<std::string, uint32_t> g_vtables;       // interface name -> guest vtable

template <typename T>
T* Host(uint32_t guest) {
    return static_cast<T*>(g_hosts.Get(R32(guest + 4)));
}

// An object pointer the game passes as an argument (SetTexture, SetStreamSource, ...). the game sometimes hands over a
// stale raster's pointer that is no wrapper at all: logged and treated as NULL (valid for those calls) instead of
// reading a host slot out of garbage.
template <typename T>
T* Unwrap(uint32_t guest) {
    if (!guest) return nullptr;
    uint32_t index = R32(guest + 4);
    if (!g_hosts.Valid(index)) {
        static std::atomic<int> logged{0};
        if (logged++ < 20) Log("d3d9: %08x is not a D3D object (vtable %08x, index %08x); used as NULL", guest, R32(guest), index);
        return nullptr;
    }
    return Host<T>(guest);
}

uint32_t WrapAs(void* host, const char* iface) {
    if (!host) return 0;
    std::lock_guard<std::recursive_mutex> lock(g_mutex);
    auto vt = g_vtables.find(iface);
    if (vt == g_vtables.end()) Fatal("d3d9: no vtable for %s", iface);
    auto it = g_guest_of.find(host);
    if (it != g_guest_of.end() && R32(it->second) == vt->second) return it->second;
    uint32_t g = HeapAlloc(16);
    W32(g, vt->second);
    W32(g + 4, g_hosts.Append(host));
    g_guest_of[host] = g;
    return g;
}

void DeadQueryInterface(Ctx* c) {
    if (Arg(c, 2)) W32(Arg(c, 2), 0);
    Return(c, E_NOINTERFACE, 3);
}
void DeadAddRef(Ctx* c) { Return(c, 0, 1); }
void DeadRelease(Ctx* c) {
    static int logged = 0;
    if (logged++ < 20) Log("d3d9: Release of an already released object %08x (from %08x) ignored", Arg(c, 0), R32(c->esp));
    Return(c, 0, 1);
}
void DeadMethod(Ctx* c) { Fatal("d3d9: method call on a released object %08x (from %08x)", Arg(c, 0), R32(c->esp)); }
uint32_t DeadVtable() {
    static uint32_t vt = [] {
        static const ImportDef defs[] = {{"d3d9.com", "Dead::QueryInterface", DeadQueryInterface},
                                         {"d3d9.com", "Dead::AddRef", DeadAddRef},
                                         {"d3d9.com", "Dead::Release", DeadRelease},
                                         {"d3d9.com", "Dead::Method", DeadMethod}};
        RegisterImports(defs, 4);
        uint32_t t = HeapAlloc(4 * 128);
        for (uint32_t k = 0; k < 128; ++k) W32(t + 4 * k, ImportThunk("d3d9.com", defs[k < 3 ? k : 3].name));
        return t;
    }();
    return vt;
}

void Forget(uint32_t guest) {
    std::lock_guard<std::recursive_mutex> lock(g_mutex);
    uint32_t index = R32(guest + 4);
    auto it = g_guest_of.find(g_hosts.Get(index));
    if (it != g_guest_of.end() && it->second == guest) g_guest_of.erase(it);
    g_hosts.Set(index, nullptr);
    // The guest block is not reused. Its vtable becomes the dead one: a late Release or AddRef from the game (the
    // engine releases some rasters once more than it acquired, which Windows tolerates for objects the device still
    // holds) does nothing, and any other method stops with a clear message instead of jumping through garbage.
    W32(guest, DeadVtable());
}

uint32_t Wrap(IDirect3D9* p) { return WrapAs(p, "IDirect3D9"); }
uint32_t Wrap(IDirect3DDevice9* p) { return WrapAs(p, "IDirect3DDevice9"); }
uint32_t Wrap(IDirect3DSwapChain9* p) { return WrapAs(p, "IDirect3DSwapChain9"); }
uint32_t Wrap(IDirect3DSurface9* p) { return WrapAs(p, "IDirect3DSurface9"); }
uint32_t Wrap(IDirect3DVolume9* p) { return WrapAs(p, "IDirect3DVolume9"); }
uint32_t Wrap(IDirect3DVertexBuffer9* p) { return WrapAs(p, "IDirect3DVertexBuffer9"); }
uint32_t Wrap(IDirect3DIndexBuffer9* p) { return WrapAs(p, "IDirect3DIndexBuffer9"); }
uint32_t Wrap(IDirect3DTexture9* p) { return WrapAs(p, "IDirect3DTexture9"); }
uint32_t Wrap(IDirect3DCubeTexture9* p) { return WrapAs(p, "IDirect3DCubeTexture9"); }
uint32_t Wrap(IDirect3DVolumeTexture9* p) { return WrapAs(p, "IDirect3DVolumeTexture9"); }
uint32_t Wrap(IDirect3DVertexDeclaration9* p) { return WrapAs(p, "IDirect3DVertexDeclaration9"); }
uint32_t Wrap(IDirect3DVertexShader9* p) { return WrapAs(p, "IDirect3DVertexShader9"); }
uint32_t Wrap(IDirect3DPixelShader9* p) { return WrapAs(p, "IDirect3DPixelShader9"); }
uint32_t Wrap(IDirect3DStateBlock9* p) { return WrapAs(p, "IDirect3DStateBlock9"); }
uint32_t Wrap(IDirect3DQuery9* p) { return WrapAs(p, "IDirect3DQuery9"); }
uint32_t Wrap(IDirect3DBaseTexture9* p) {
    if (!p) return 0;
    switch (p->GetType()) {
        case D3DRTYPE_CUBETEXTURE: return WrapAs(p, "IDirect3DCubeTexture9");
        case D3DRTYPE_VOLUMETEXTURE: return WrapAs(p, "IDirect3DVolumeTexture9");
        default: return WrapAs(p, "IDirect3DTexture9");
    }
}

HWND HostHwnd(uint32_t guest_hwnd) { return guest_hwnd ? reinterpret_cast<HWND>(g_sdl_window) : nullptr; }

void ReturnFStd(Ctx* c, float v, int args) {
    c->st_top = (c->st_top - 1) & 7;
    c->st[c->st_top] = v;
    c->ret_target = Pop32(c);
    c->esp += 4 * args;
}

void ForgetResource(void* host);  // lock shadows and texture adaptation state of a released object

// Vertex and index buffers whose last reference the engine dropped live on for a few frames: the engine sometimes
// still locks a buffer right after releasing it, which on Windows works (the object outlives its last public
// reference while the device uses it) but would hit the bridge's null vtable here. The bridge keeps the engine's
// last reference and drops it at a later Present (or before Reset, which needs default-pool buffers gone).
struct Grave {
    uint32_t guest;
    IUnknown* host;
    uint32_t frame;
};
std::vector<Grave> g_graves;
uint32_t g_present_count = 0;
}  // namespace
std::atomic<uint64_t> g_frames{0};  // presented frames (watchdog, perf log)
extern std::atomic<float> g_fps;  // main.cpp: frames per second over the last second
namespace {
constexpr uint32_t kGraveFrames = 3;

ULONG RefCount(IUnknown* p) {
    p->AddRef();
    return p->Release();
}

void DrainGraves(bool all) {
    std::lock_guard<std::recursive_mutex> lock(g_mutex);
    size_t kept = 0;
    for (const Grave& gr : g_graves) {
        if (!all && g_present_count - gr.frame < kGraveFrames) {
            g_graves[kept++] = gr;
            continue;
        }
        if (RefCount(gr.host) == 1) {
            ForgetResource(gr.host);
            Forget(gr.guest);
        }
        gr.host->Release();  // revived by the engine meanwhile: its own references keep it
    }
    g_graves.resize(kept);
}

template <typename T>
void ReleaseImpl(Ctx* c) {
    uint32_t g = Arg(c, 0);
    T* host = Host<T>(g);
    if (!host) {  // a queued release that was already overtaken
        Return(c, 0, 1);
        return;
    }
    if constexpr (std::is_same_v<T, IDirect3DVertexBuffer9> || std::is_same_v<T, IDirect3DIndexBuffer9>) {
        std::lock_guard<std::recursive_mutex> lock(g_mutex);
        for (const Grave& gr : g_graves) {
            if (gr.host == host && RefCount(host) == 1) {  // released again while already pending
                Return(c, 0, 1);
                return;
            }
        }
        if (RefCount(host) == 1) {
            g_graves.push_back({g, host, g_present_count});
            Return(c, 0, 1);
            return;
        }
    }
    ULONG r = host->Release();
    if (r == 0) {
        ForgetResource(host);
        Forget(g);
    }
    Return(c, r, 1);
}

template <typename T>
void QueryInterfaceImpl(Ctx* c) {
    uint32_t g = Arg(c, 0), out = Arg(c, 2);
    const GUID& riid = *Ptr<GUID>(Arg(c, 1));
    if (riid == __uuidof(IUnknown) || riid == __uuidof(T)) {
        Host<T>(g)->AddRef();
        W32(out, g);
        Return(c, S_OK, 3);
        return;
    }
    static int logged;  // the engine asks every frame or so
    if (logged < 8 && ++logged) Log("d3d9: QueryInterface for an unsupported interface %08x", unsigned(riid.Data1));
    W32(out, 0);
    Return(c, E_NOINTERFACE, 3);
}

// ---- present parameters: 56 bytes in guest memory, hDeviceWindow at +28 ----
D3DPRESENT_PARAMETERS ToHost(uint32_t g) {
    D3DPRESENT_PARAMETERS p = {};
    p.BackBufferWidth = R32(g + 0);
    p.BackBufferHeight = R32(g + 4);
    p.BackBufferFormat = D3DFORMAT(R32(g + 8));
    p.BackBufferCount = R32(g + 12);
    p.MultiSampleType = D3DMULTISAMPLE_TYPE(R32(g + 16));
    p.MultiSampleQuality = R32(g + 20);
    p.SwapEffect = D3DSWAPEFFECT(R32(g + 24));
    p.hDeviceWindow = HostHwnd(R32(g + 28) ? R32(g + 28) : HostWindow());
    p.Windowed = R32(g + 32);
    p.EnableAutoDepthStencil = R32(g + 36);
    p.AutoDepthStencilFormat = D3DFORMAT(R32(g + 40));
    p.Flags = R32(g + 44);
    p.FullScreen_RefreshRateInHz = R32(g + 48);
    p.PresentationInterval = R32(g + 52);
    // Android: the SDL window already covers the screen and exclusive fullscreen has no meaning there.
#ifdef __ANDROID__
    const bool windowed = true;
#else
    const bool windowed = getenv("WITCHERRE_WINDOWED") != nullptr;
#endif
    if (windowed) {
        p.Windowed = TRUE;
        p.FullScreen_RefreshRateInHz = 0;
    }
    return p;
}

void ToGuest(const D3DPRESENT_PARAMETERS& p, uint32_t g) {
    W32(g + 0, p.BackBufferWidth);
    W32(g + 4, p.BackBufferHeight);
    W32(g + 8, p.BackBufferFormat);
    W32(g + 12, p.BackBufferCount);
    W32(g + 16, p.MultiSampleType);
    W32(g + 20, p.MultiSampleQuality);
    W32(g + 24, p.SwapEffect);
    W32(g + 28, HostWindow());
    W32(g + 36, p.EnableAutoDepthStencil);
    W32(g + 40, p.AutoDepthStencilFormat);
    W32(g + 44, p.Flags);
    W32(g + 52, p.PresentationInterval);
}

// ---- lock shadows ----
struct Shadow {
    uint32_t guest = 0, capacity = 0, size = 0;
    void* host = nullptr;
    bool write_back = false;
    bool locked = false;
    std::chrono::steady_clock::time_point used{};
};
// Most resources are locked once, while they load: their guest buffers (some 250 MB in a level) go back to the heap a
// few seconds after the last unlock, a few map entries looked at per lock. The next lock makes a new one.
template <typename Map>
void DropIdleBuffers(Map& map, typename Map::key_type& cursor) {
    const auto now = std::chrono::steady_clock::now();
    auto it = map.upper_bound(cursor);
    for (int i = 0; i < 8 && it != map.end(); ++i, ++it) {
        cursor = it->first;
        auto& b = it->second;
        // Small ones stay (a few MiB in all): long after loading the game copies low mip levels into other textures.
        if (b.locked || !b.guest || b.capacity <= 1024 || now - b.used < std::chrono::seconds(3)) continue;
        HeapFree(b.guest);
        b.guest = b.capacity = 0;
    }
    if (it == map.end()) cursor = {};
}
std::map<std::pair<void*, uint32_t>, Shadow> g_shadows;  // (object, subresource) -> shadow

bool IsBlockCompressed(D3DFORMAT f) {
    return f == D3DFMT_DXT1 || f == D3DFMT_DXT2 || f == D3DFMT_DXT3 || f == D3DFMT_DXT4 || f == D3DFMT_DXT5 ||
           f == D3DFORMAT(MAKEFOURCC('A', 'T', 'I', '1')) || f == D3DFORMAT(MAKEFOURCC('A', 'T', 'I', '2'));
}

// Maps the host's locked memory into a guest buffer: copies it in unless the lock discards or never overwrites
// (the guest then only writes), and remembers to copy it back on unlock unless read-only.
// `reach`: how far the game may write from the returned pointer without harm on Windows, where it points into the
// resource itself (buffers: to the end of the buffer, even past the locked range). The shadow covers all of it, so
// such writes land in it instead of the guest heap next to it; only the locked `size` is copied back.
std::atomic<uint64_t> g_shadow_bytes{0}, g_shadow_calls{0}, g_shadow_ns{0};  // copies between guest and host locks, for the perf line
// The copies run without g_mutex: a texture level of 4 MB copied by the engine's streaming thread must not hold up
// the render thread, whose buffer locks take the same mutex. A shadow belongs to one subresource, which the engine
// locks from one thread at a time and does not release while locked, so the fields read under the lock stay valid.
void ShadowCopy(void* dst, const void* src, uint32_t size) {
    auto t0 = std::chrono::steady_clock::now();
    memcpy(dst, src, size);
    g_shadow_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
    g_shadow_bytes += size;
}
uint32_t ShadowLock(void* object, uint32_t sub, void* host, uint32_t size, DWORD flags, uint32_t reach = 0) {
    uint32_t guest;
    {
        std::lock_guard<std::recursive_mutex> lock(g_mutex);
        static std::pair<void*, uint32_t> cursor;
        DropIdleBuffers(g_shadows, cursor);
        Shadow& s = g_shadows[{object, sub}];
        s.locked = true;
        uint32_t need = reach > size ? reach : size;
        if (s.capacity < need) {
            if (s.guest) HeapFree(s.guest);
            s.guest = HeapAlloc(need);
            s.capacity = need;
        }
        s.size = size;
        s.host = host;
        s.write_back = !(flags & D3DLOCK_READONLY);
        guest = s.guest;
    }
    if (!(flags & (D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE))) ShadowCopy(Ptr<void>(guest), host, size);
    ++g_shadow_calls;
    return guest;
}

void ShadowUnlock(void* object, uint32_t sub) {
    void* host;
    uint32_t guest, size;
    {
        std::lock_guard<std::recursive_mutex> lock(g_mutex);
        auto it = g_shadows.find({object, sub});
        if (it == g_shadows.end() || !it->second.host) return;
        Shadow& s = it->second;
        s.locked = false;
        s.used = std::chrono::steady_clock::now();
        host = s.host;
        guest = s.guest;
        size = s.write_back ? s.size : 0;
        s.host = nullptr;
    }
    if (size) ShadowCopy(host, Ptr<void>(guest), size);
}

void ForgetShadows(void* object) {
    std::lock_guard<std::recursive_mutex> lock(g_mutex);
    for (auto it = g_shadows.lower_bound({object, 0}); it != g_shadows.end() && it->first.first == object;) {
        if (it->second.guest) HeapFree(it->second.guest);
        it = g_shadows.erase(it);
    }
}

uint32_t RectRows(const D3DSURFACE_DESC& d, const RECT* r) {
    uint32_t h = r ? uint32_t(r->bottom - r->top) : d.Height;
    return IsBlockCompressed(d.Format) ? (h + 3) / 4 : h;
}

// LockRect common part: D3DLOCKED_RECT in guest memory is {INT Pitch; void* pBits} (8 bytes).
void LockRectCommon(Ctx* c, void* object, uint32_t sub, HRESULT hr, const D3DLOCKED_RECT& lr,
                    const D3DSURFACE_DESC& desc, const RECT* rect, DWORD flags, uint32_t out, int args) {
    if (SUCCEEDED(hr)) {
        uint32_t size = uint32_t(lr.Pitch) * RectRows(desc, rect);
        // A system memory texture is plain memory on Windows: writes through a read-only lock stick. The game decodes
        // Bink frames into the plane buffers it locked read-only, so the shadow is copied back either way.
        if (desc.Pool == D3DPOOL_SYSTEMMEM) flags &= ~DWORD(D3DLOCK_READONLY);
        W32(out, uint32_t(lr.Pitch));
        W32(out + 4, ShadowLock(object, sub, lr.pBits, size, flags));
    }
    Return(c, uint32_t(hr), args);
}

// ---- texture adaptation for mobile GPUs ----
// Invisible to the engine, which keeps seeing the textures it asked for:
//   - mip skipping (setting texture_skip_mips): a large mipmapped texture is created `skip` levels smaller; the
//     guest's top levels go to a scratch buffer and are dropped. Halves texture resolution per level, quarters
//     memory and bandwidth.
//   - DXT decoding (setting decode_dxt, automatic when the GPU has no BC formats, e.g. Mali): DXT1/3/5 textures are
//     created as A8R8G8B8 and decoded on unlock.
struct TexAdapt {
    D3DFORMAT format;   // what the guest asked for
    UINT width, height;
    UINT skip;          // guest level L is host level L - skip; levels below skip are dropped
    bool decode;        // host texture is decode_format, guest writes DXT blocks
    D3DFORMAT decode_format;  // A8R8G8B8, or A1R5G5B5 for DXT1 (half the memory, keeps its 1-bit alpha)
};
std::unordered_map<void*, TexAdapt> g_adapt;  // host texture -> adaptation, only for adapted textures
int g_skip_mips = -1;                          // resolved on first texture
UINT g_skip_min_size = 512;                    // only textures at least this large (larger side) lose levels
bool g_decode_dxt = false;
// ASTC 4x4 instead of decoded pixels (dxt_astc.h), a quarter of the memory. Set for one D3DX load at a time: the file
// is known then, so a texture whose alpha would suffer stays decoded.
constexpr D3DFORMAT kAstc = D3DFORMAT(MAKEFOURCC('A', 'S', '4', '4'));
bool g_astc = false;
thread_local bool t_astc = false;
bool g_decode_16bit = false;  // decode_16bit: DXT1 -> A1R5G5B5 (half the memory, but breaks models: off by default)

bool IsDxt(D3DFORMAT f) {
    return f == D3DFMT_DXT1 || f == D3DFMT_DXT2 || f == D3DFMT_DXT3 || f == D3DFMT_DXT4 || f == D3DFMT_DXT5;
}

// Bytes per 4x4 block (DXT) or per pixel (plain formats the adaptation handles); 0 = not adaptable.
UINT BlockBytes(D3DFORMAT f) {
    switch (f) {
        case D3DFMT_DXT1: return 8;
        case D3DFMT_DXT2: case D3DFMT_DXT3: case D3DFMT_DXT4: case D3DFMT_DXT5: return 16;
        case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8: return 4;
        default: return 0;
    }
}

// Pitch and row count of a guest level (or of `rect` within it) in the guest's format.
void GuestLevelLayout(D3DFORMAT f, UINT w, UINT h, const RECT* rect, UINT* pitch, UINT* rows) {
    UINT rh = rect ? UINT(rect->bottom - rect->top) : h;
    if (IsDxt(f)) {
        *pitch = ((w + 3) / 4) * BlockBytes(f);
        *rows = (rh + 3) / 4;
    } else {
        *pitch = w * BlockBytes(f);
        *rows = rh;
    }
}

const TexAdapt* AdaptOf(void* host) {
    std::lock_guard<std::recursive_mutex> lock(g_mutex);
    auto it = g_adapt.find(host);
    return it == g_adapt.end() ? nullptr : &it->second;
}

thread_local bool t_no_skip = false;  // a D3DX load of a file that already lost its top levels (DropTopLevels)

void ResolveSkip() {
    if (g_skip_mips < 0) {
#ifdef __ANDROID__
        // Decoded DXT (Mali) takes about 820 MB at full size: phones with 8 GB keep every texture as it is.
        const long long mib = (long long)sysconf(_SC_PHYS_PAGES) * sysconf(_SC_PAGESIZE) >> 20;
        // Left compressed (Adreno, Xclipse) or as ASTC they are a quarter of that or less: one level less is dropped.
        g_skip_mips = SettingInt("texture_skip_mips",
                                 g_decode_dxt && !g_astc ? (mib >= 7000 ? 0 : mib >= 5000 ? 1 : 2) : (mib >= 5000 ? 0 : 1));
#else
        g_skip_mips = SettingInt("texture_skip_mips", 0);
#endif
#ifdef __ANDROID__
        g_skip_min_size = UINT(SettingInt("texture_skip_min_size", 256));
#else
        g_skip_min_size = UINT(SettingInt("texture_skip_min_size", 512));
#endif
        Log("textures: skip %d mip level(s) of textures >= %u, decode DXT %s", g_skip_mips, g_skip_min_size,
            g_decode_dxt ? "on" : "off");
    }
}

// How many levels a plain mipmapped w x h texture loses (levels: 0 = the whole chain).
UINT SkipFor(UINT w, UINT h, UINT levels) {
    ResolveSkip();
    if (levels == 1 || (w > h ? w : h) < g_skip_min_size) return 0;
    UINT skip = UINT(g_skip_mips);
    // Keep at least one level and 4x4 blocks on the host.
    while (skip && ((levels && skip >= levels) || (w >> skip) < 4 || (h >> skip) < 4)) --skip;
    return skip;
}

// Decides how a texture of the guest's description is created on the host.
TexAdapt PlanTexture(UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT format) {
    ResolveSkip();
    TexAdapt a{format, w, h, 0, false, D3DFMT_A8R8G8B8};
    bool plain = !(usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL | D3DUSAGE_DYNAMIC));
    if (plain && BlockBytes(format) && !t_no_skip) a.skip = SkipFor(w, h, levels);
    a.decode = plain && g_decode_dxt && IsDxt(format);
    if (a.decode && g_decode_16bit && format == D3DFMT_DXT1) a.decode_format = D3DFMT_A1R5G5B5;
    if (a.decode && t_astc) a.decode_format = kAstc;
    // Statistics: GPU memory of the top level as the guest asked for it and as created.
    static uint64_t count = 0, reduced = 0, decoded = 0, astc = 0, guest_bytes = 0, host_bytes = 0;
    UINT bb = BlockBytes(format);
    if (bb) {
        uint64_t px = uint64_t(w) * h;
        uint64_t g = IsDxt(format) ? px * bb / 16 : px * bb;
        uint64_t hpx = px >> (2 * a.skip);
        guest_bytes += g;
        host_bytes += a.decode ? hpx * (a.decode_format == kAstc ? 1 : a.decode_format == D3DFMT_A1R5G5B5 ? 2 : 4) : g >> (2 * a.skip);
    }
    ++count;
    reduced += a.skip != 0;
    decoded += a.decode;
    astc += a.decode && a.decode_format == kAstc;
    if ((count & 1023) == 0) {
        Log("textures: %llu created, %llu reduced, %llu decoded (%llu as ASTC); top levels %llu MiB -> %llu MiB",
            (unsigned long long)count, (unsigned long long)reduced, (unsigned long long)decoded, (unsigned long long)astc,
            (unsigned long long)(guest_bytes >> 20), (unsigned long long)(host_bytes >> 20));
    }
    return a;
}

// ---- DXT decoding into A8R8G8B8 (dxt.h) ----
// Guest DXT data (rows of blocks `pitch` bytes apart) -> host pixels of a w x h region.
void DecodeDxt(D3DFORMAT f, const uint8_t* src, UINT pitch, UINT w, UINT h, uint8_t* dst, INT dst_pitch,
               D3DFORMAT dst_format) {
    if (dst_format == kAstc) {
        const auto rows = f == D3DFMT_DXT1 ? dxt_astc::Rows<1> : dxt_astc::Rows<5>;
        ParallelRows((h + 3) / 4, 16, [&](unsigned a, unsigned b) { rows(src + a * pitch, pitch, w, (b - a) * 4, dst + int(a) * dst_pitch, dst_pitch); });
        return;
    }
    const auto rows = f == D3DFMT_DXT1 ? dxt::Rows<1> : f == D3DFMT_DXT2 || f == D3DFMT_DXT3 ? dxt::Rows<3> : dxt::Rows<5>;
    ParallelRows((h + 3) / 4, 16, [&](unsigned a, unsigned b) { rows(src, pitch, w, h, dst, dst_pitch, dst_format == D3DFMT_A1R5G5B5, a, b); });
}

// ---- locks of adapted textures ----
struct AdaptedLock {
    uint32_t guest = 0, capacity = 0;  // guest buffer in the guest format
    UINT pitch = 0;
    D3DFORMAT format = D3DFMT_UNKNOWN, decode_format = D3DFMT_A8R8G8B8;
    UINT width = 0, height = 0;         // region being written
    uint8_t* host = nullptr;            // locked host memory (decode target), null for dropped levels
    INT host_pitch = 0;
    bool locked = false;
    bool discard = false;  // a read-only lock: nothing to carry back
    std::chrono::steady_clock::time_point used{};
};
std::map<std::pair<void*, uint32_t>, AdaptedLock> g_adapted_locks;

// Locks guest level `level` of an adapted texture whose host level is locked through `lock_host`
// (HRESULT(UINT host_level, D3DLOCKED_RECT*)); writes D3DLOCKED_RECT to the guest.
template <typename LockHost>
HRESULT AdaptedLockRect(void* tex, uint32_t sub, const TexAdapt& a, UINT level, const RECT* rect, DWORD flags,
                        uint32_t out, LockHost lock_host) {
    UINT w = a.width >> level ? a.width >> level : 1, h = a.height >> level ? a.height >> level : 1;
    UINT pitch, rows;
    GuestLevelLayout(a.format, w, h, rect, &pitch, &rows);
    D3DLOCKED_RECT lr{};
    bool dropped = level < a.skip;
    if (!dropped) {
        HRESULT hr = lock_host(level - a.skip, &lr);
        if (FAILED(hr)) return hr;
        if (!a.decode) {  // same format and size on the host: plain shadow
            W32(out, uint32_t(lr.Pitch));
            W32(out + 4, ShadowLock(tex, sub, lr.pBits, uint32_t(lr.Pitch) * rows, flags));
            return D3D_OK;
        }
    }
    std::lock_guard<std::recursive_mutex> lock(g_mutex);
    static std::pair<void*, uint32_t> cursor;
    DropIdleBuffers(g_adapted_locks, cursor);
    AdaptedLock& l = g_adapted_locks[{tex, sub}];
    // shortcut: a texture locked again long after its load gets an empty buffer, not its old blocks; keep a copy of
    // those that log this if the engine ever does it (never seen in play).
    if (!l.guest && l.capacity == 0 && l.pitch) Log("texture %p level %u locked again after its buffer went", tex, level);
    l.locked = true;
    l.discard = false;
    uint32_t size = pitch * rows;
    if (l.capacity < size) {
        if (l.guest) HeapFree(l.guest);
        l.guest = HeapAlloc(size);
        l.capacity = size;
    }
    l.pitch = pitch;
    l.format = a.format;
    l.decode_format = a.decode_format;
    l.width = rect ? UINT(rect->right - rect->left) : w;
    l.height = rect ? UINT(rect->bottom - rect->top) : h;
    l.host = dropped ? nullptr : static_cast<uint8_t*>(lr.pBits);
    l.host_pitch = lr.Pitch;
    W32(out, pitch);
    W32(out + 4, l.guest);
    return D3D_OK;
}

// Returns true when the lock was a decoded or dropped one (the host level, if any, must still be unlocked).
bool AdaptedUnlock(void* tex, uint32_t sub, bool* host_locked) {
    std::lock_guard<std::recursive_mutex> lock(g_mutex);
    auto it = g_adapted_locks.find({tex, sub});
    if (it == g_adapted_locks.end() || !it->second.guest) return false;
    AdaptedLock& l = it->second;
    *host_locked = l.host != nullptr;
    l.locked = false;
    l.used = std::chrono::steady_clock::now();
    if (l.host && !l.discard) {
        DecodeDxt(l.format, Ptr<uint8_t>(l.guest), l.pitch, l.width, l.height, l.host, l.host_pitch, l.decode_format);
    }
    l.host = nullptr;
    return true;
}

void ForgetResource(void* host) {
    ForgetShadows(host);
    std::lock_guard<std::recursive_mutex> lock(g_mutex);
    g_adapt.erase(host);
    for (auto it = g_adapted_locks.lower_bound({host, 0}); it != g_adapted_locks.end() && it->first.first == host;) {
        if (it->second.guest) HeapFree(it->second.guest);
        it = g_adapted_locks.erase(it);
    }
}

// D3DXCreateTextureFromFileInMemoryEx copies a DXT file's blocks through GetSurfaceLevel. While it runs (below),
// those surfaces show the guest's format like the texture itself; otherwise D3DX sees A8R8G8B8 and converts every
// pixel in software (15 s of the first level load).
thread_local bool t_dxt_surfaces = false;
struct SurfaceLevel {
    IDirect3DSurface9* surface;
    IDirect3DTexture9* texture;
    UINT level;
};
thread_local std::vector<SurfaceLevel> t_surfaces;

const SurfaceLevel* AdaptedSurface(void* surface) {
    for (const SurfaceLevel& s : t_surfaces)
        if (s.surface == surface) return &s;
    return nullptr;
}

// Guest view of a level description: guest size and format.
void AdaptDesc(const TexAdapt& a, UINT level, D3DSURFACE_DESC* d) {
    d->Format = a.format;
    d->Width = a.width >> level ? a.width >> level : 1;
    d->Height = a.height >> level ? a.height >> level : 1;
}


// ---- display modes ----
// With override_modes (default on a phone) the engine sees modes of the render resolution instead of the screen's:
// the render size (render_height) first, then 540p/720p/900p/1080p at the screen's aspect ratio. Its default
// fullscreen choice, the back buffer and the window client area then agree, and touch coordinates map 1:1.
bool OverrideModes() {
    static const bool on = SettingInt("override_modes", TouchMode()) != 0;
    return on;
}

std::vector<D3DDISPLAYMODE> Modes() {
    static std::vector<D3DDISPLAYMODE> modes;
    if (modes.empty()) {
        int cw, ch;
        ClientSize(&cw, &ch);
        modes.push_back({UINT(cw), UINT(ch), 60, D3DFMT_X8R8G8B8});
        for (UINT h : {540u, 720u, 900u, 1080u}) {
            UINT w = (UINT(uint64_t(h) * UINT(cw) / UINT(ch)) + 4) & ~7u;
            if (h != UINT(ch)) modes.push_back({w, h, 60, D3DFMT_X8R8G8B8});
        }
    }
    return modes;
}

void WriteMode(uint32_t out, const D3DDISPLAYMODE& m) {
    W32(out, m.Width);
    W32(out + 4, m.Height);
    W32(out + 8, m.RefreshRate);
    W32(out + 12, uint32_t(m.Format));
}

// ---- Direct3DCreate9 ----
void x_Direct3DCreate9(Ctx* c) {
    RunSelfTest();
    IDirect3D9* d3d = Direct3DCreate9(Arg(c, 0));
    Log("Direct3DCreate9(%u) -> %p", Arg(c, 0), static_cast<void*>(d3d));
    if (!d3d) VulkanDriverCrashed();  // the next start takes another driver or DXVK
    // GPUs without BC formats (Mali, PowerVR) get DXT textures decoded on the CPU; decode_dxt=1/0 forces it.
    if (d3d) {
        bool bc = SUCCEEDED(d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, 0, D3DRTYPE_TEXTURE,
                                                   D3DFMT_DXT5));
        g_decode_dxt = SettingInt("decode_dxt", bc ? 0 : 1) != 0;
        bool a1r5 = SUCCEEDED(d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, 0, D3DRTYPE_TEXTURE,
                                                     D3DFMT_A1R5G5B5));
#ifdef __ANDROID__
        // Off: with DXT1 as A1R5G5B5 parts of the character models vanish and the world loses its detail.
        g_decode_16bit = a1r5 && SettingInt("decode_16bit", 0) != 0;
#else
        g_decode_16bit = a1r5 && SettingInt("decode_16bit", 0) != 0;
#endif
        g_astc = g_decode_dxt && SettingInt("decode_astc", 1) != 0 &&
                 SUCCEEDED(d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, 0, D3DRTYPE_TEXTURE, kAstc));
        Log("GPU BC (DXT) textures: %s, decoding %s%s%s", bc ? "supported" : "not supported", g_decode_dxt ? "on" : "off",
            g_decode_dxt && g_decode_16bit ? " (DXT1 as 16-bit)" : "", g_astc ? ", as ASTC" : "");
    }
    Return(c, Wrap(d3d), 1);
}

}  // namespace

// ---------------- manual methods ----------------
#define M(iface, method) void Manual_##iface##_##method(Ctx* c)

M(IDirect3D9, GetAdapterMonitor) { Return(c, 1, 2); }
M(IDirect3D9, GetAdapterDisplayMode) {
    // (this, Adapter, pMode)
    if (!OverrideModes()) {
        Return(c, uint32_t(Host<IDirect3D9>(Arg(c, 0))->GetAdapterDisplayMode(Arg(c, 1), Ptr<D3DDISPLAYMODE>(Arg(c, 2)))),
               3);
        return;
    }
    WriteMode(Arg(c, 2), Modes()[0]);
    Return(c, D3D_OK, 3);
}
M(IDirect3D9, GetAdapterModeCount) {
    // (this, Adapter, Format)
    if (!OverrideModes()) {
        Return(c, Host<IDirect3D9>(Arg(c, 0))->GetAdapterModeCount(Arg(c, 1), D3DFORMAT(Arg(c, 2))), 3);
        return;
    }
    D3DFORMAT f = D3DFORMAT(Arg(c, 2));
    Return(c, f == D3DFMT_X8R8G8B8 || f == D3DFMT_A8R8G8B8 ? uint32_t(Modes().size()) : 0u, 3);
}
M(IDirect3D9, EnumAdapterModes) {
    // (this, Adapter, Format, Mode, pMode)
    if (!OverrideModes()) {
        Return(c, uint32_t(Host<IDirect3D9>(Arg(c, 0))->EnumAdapterModes(Arg(c, 1), D3DFORMAT(Arg(c, 2)), Arg(c, 3),
                                                                        Ptr<D3DDISPLAYMODE>(Arg(c, 4)))),
               5);
        return;
    }
    auto modes = Modes();
    if (Arg(c, 3) >= modes.size()) {
        Return(c, uint32_t(D3DERR_INVALIDCALL), 5);
        return;
    }
    D3DDISPLAYMODE m = modes[Arg(c, 3)];
    m.Format = D3DFORMAT(Arg(c, 2));
    WriteMode(Arg(c, 4), m);
    Return(c, D3D_OK, 5);
}
M(IDirect3DDevice9, GetDisplayMode) {
    // (this, iSwapChain, pMode)
    if (!OverrideModes()) {
        Return(c, uint32_t(Host<IDirect3DDevice9>(Arg(c, 0))->GetDisplayMode(Arg(c, 1),
                                                                            Ptr<D3DDISPLAYMODE>(Arg(c, 2)))),
               3);
        return;
    }
    WriteMode(Arg(c, 2), Modes()[0]);
    Return(c, D3D_OK, 3);
}

bool WaitForWindow(int seconds);  // below, with the surface state

M(IDirect3D9, CreateDevice) {
    PerfMainThread();
    D3DPRESENT_PARAMETERS pp = ToHost(Arg(c, 5));
    IDirect3DDevice9* dev = nullptr;
    // The Vulkan surface needs the window on screen: if the player switched to another app during startup, the
    // device would fail with a lost surface. Wait for the window, and retry a failure that happened while it was gone.
    HRESULT hr = D3DERR_INVALIDCALL;
    for (int attempt = 0; attempt < 5; ++attempt) {
        WaitForWindow(600);
        D3DPRESENT_PARAMETERS try_pp = pp;
        hr = Host<IDirect3D9>(Arg(c, 0))->CreateDevice(Arg(c, 1), D3DDEVTYPE(Arg(c, 2)), HostHwnd(Arg(c, 3)),
                                                     Arg(c, 4), &try_pp, &dev);
        if (SUCCEEDED(hr)) {
            pp = try_pp;
            break;
        }
        if (!WaitForWindow(0)) {
            Log("CreateDevice -> %08x while the window was away, retrying", uint32_t(hr));
            continue;
        }
        break;  // failed with the window on screen: a real driver problem
    }
    Log("CreateDevice %ux%u fmt %u windowed %u msaa %u/%u interval %u -> %08x", pp.BackBufferWidth,
        pp.BackBufferHeight, pp.BackBufferFormat, pp.Windowed, pp.MultiSampleType, pp.MultiSampleQuality,
        pp.PresentationInterval, uint32_t(hr));
    // The engine does not check: without a device it crashes on the next call. The DXVK log says why it failed.
    if (FAILED(hr) && pp.MultiSampleType != D3DMULTISAMPLE_NONE) {
        // The engine probes multisampling by creating test devices until one fails: that is an answer, not an error.
        W32(Arg(c, 6), 0);
        Return(c, uint32_t(hr), 7);
        return;
    }
    if (FAILED(hr)) {
        VulkanDriverCrashed();  // the next start takes another driver or DXVK
        StartupFailure("The graphics driver could not create the D3D9 device (DXVK on Vulkan). "
                       "See app_process64_d3d9.log for the reason.");
    }
    if (OverrideModes()) SetClientSize(int(pp.BackBufferWidth), int(pp.BackBufferHeight));
    const bool fullscreen = !R32(Arg(c, 5) + 32);
    ToGuest(pp, Arg(c, 5));
    W32(Arg(c, 6), Wrap(dev));
    if (fullscreen) SendWindowSize();  // Direct3D resizes a fullscreen device's window
    Return(c, uint32_t(hr), 7);
}
M(IDirect3DDevice9, GetCreationParameters) {
    D3DDEVICE_CREATION_PARAMETERS p;
    HRESULT hr = Host<IDirect3DDevice9>(Arg(c, 0))->GetCreationParameters(&p);
    uint32_t g = Arg(c, 1);
    W32(g, p.AdapterOrdinal);
    W32(g + 4, p.DeviceType);
    W32(g + 8, HostWindow());
    W32(g + 12, p.BehaviorFlags);
    Return(c, uint32_t(hr), 2);
}
M(IDirect3DDevice9, SetCursorProperties) {
    Return(c, uint32_t(Host<IDirect3DDevice9>(Arg(c, 0))->SetCursorProperties(
                  Arg(c, 1), Arg(c, 2), Unwrap<IDirect3DSurface9>(Arg(c, 3)))),
           4);
}
M(IDirect3DDevice9, CreateAdditionalSwapChain) {
    D3DPRESENT_PARAMETERS pp = ToHost(Arg(c, 1));
    IDirect3DSwapChain9* sc = nullptr;
    HRESULT hr = Host<IDirect3DDevice9>(Arg(c, 0))->CreateAdditionalSwapChain(&pp, &sc);
    ToGuest(pp, Arg(c, 1));
    W32(Arg(c, 2), SUCCEEDED(hr) ? Wrap(sc) : 0);
    Return(c, uint32_t(hr), 3);
}
#ifdef WITCHERRE_PGO_GEN
extern "C" int __llvm_profile_write_file(void);
#endif
void LazyDsReset();
void LazyDsPoll(IDirect3DDevice9* dev);
void AbPoll(uint64_t frame);
void EnvFrameReset();
extern int g_ab;
M(IDirect3DDevice9, Reset) {
    D3DPRESENT_PARAMETERS pp = ToHost(Arg(c, 1));
    DrainGraves(true);
    LazyDsReset();
    HRESULT hr = Host<IDirect3DDevice9>(Arg(c, 0))->Reset(&pp);
    Log("Reset %ux%u msaa %u/%u interval %u -> %08x", pp.BackBufferWidth, pp.BackBufferHeight, pp.MultiSampleType,
        pp.MultiSampleQuality, pp.PresentationInterval, uint32_t(hr));
    if (SUCCEEDED(hr) && OverrideModes()) SetClientSize(int(pp.BackBufferWidth), int(pp.BackBufferHeight));
    const bool fullscreen = !R32(Arg(c, 1) + 32);
    ToGuest(pp, Arg(c, 1));
    if (SUCCEEDED(hr) && fullscreen) SendWindowSize();  // as in CreateDevice
    Return(c, uint32_t(hr), 2);
}
// Setting shot=<frame>[,<frame>...] (WITCHERRE_SHOT): the back buffer of those presents is saved as shot_<frame>.ppm in
// the working directory (debugging without a desktop screenshot tool; on Android only the game's own frame).
// Writes the back buffer as a PPM (shared by the screenshot options and the debug console's `drawshot`).
bool SaveBackbuffer(IDirect3DDevice9* dev, const std::string& name) {
    IDirect3DSurface9* bb = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return false;
    D3DSURFACE_DESC d;
    bb->GetDesc(&d);
    IDirect3DSurface9* sys = nullptr;
    D3DLOCKED_RECT lr;
    bool ok = false;
    if ((d.Format == D3DFMT_X8R8G8B8 || d.Format == D3DFMT_A8R8G8B8) &&
        SUCCEEDED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr)) &&
        SUCCEEDED(dev->GetRenderTargetData(bb, sys)) && SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
        if (FILE* f = fopen(name.c_str(), "wb")) {
            fprintf(f, "P6\n%u %u\n255\n", d.Width, d.Height);
            std::vector<uint8_t> row(3 * d.Width);
            for (uint32_t y = 0; y < d.Height; ++y) {
                const uint8_t* src = static_cast<const uint8_t*>(lr.pBits) + size_t(y) * size_t(lr.Pitch);
                for (uint32_t x = 0; x < d.Width; ++x) {
                    row[3 * x] = src[4 * x + 2];
                    row[3 * x + 1] = src[4 * x + 1];
                    row[3 * x + 2] = src[4 * x];
                }
                fwrite(row.data(), 1, row.size(), f);
            }
            fclose(f);
            ok = true;
        }
        sys->UnlockRect();
    }
    if (sys) sys->Release();
    bb->Release();
    return ok;
}
// Debug console `drawshot N`: save the frame as it is right after the N-th draw call of a frame (0-based).
std::atomic<int> g_draw_index{0}, g_shot_after_draw{-1};
void DebugAfterDraw(void* dev) {
    int n = g_draw_index.fetch_add(1);
    if (n == g_shot_after_draw.load()) {
        g_shot_after_draw = -1;
        SaveBackbuffer(static_cast<IDirect3DDevice9*>(dev), "shot_draw.ppm");
    }
}
void DebugDrawShot(int n) {
    unlink("shot_draw.ppm");
    g_shot_after_draw = n;
}
void MaybeScreenshot(IDirect3DDevice9* dev) {
    g_draw_index = 0;
    static const std::string spec_setting = Setting("shot", "");  // witcherre.ini `shot = ...` works on Android
    static const char* spec = spec_setting.empty() ? nullptr : spec_setting.c_str();
    static uint32_t frame = 0;
    ++frame;
    // On demand: a file named shot_now in the working directory (adb shell touch ...) asks for one frame.
    bool now = (frame & 15) == 0 && access("shot_now", F_OK) == 0;
    if (now) unlink("shot_now");
    if (!spec && !now) return;
    bool want = now;
    for (const char* p = spec ? spec : ""; *p;) {
        char* end;
        if (strtoul(p, &end, 10) == frame) want = true;
        p = *end ? end + 1 : end;
    }
    if (!want) return;
    IDirect3DSurface9* bb = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return;
    D3DSURFACE_DESC d;
    bb->GetDesc(&d);
    IDirect3DSurface9* sys = nullptr;
    D3DLOCKED_RECT lr;
    if ((d.Format == D3DFMT_X8R8G8B8 || d.Format == D3DFMT_A8R8G8B8) &&
        SUCCEEDED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr)) &&
        SUCCEEDED(dev->GetRenderTargetData(bb, sys)) && SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
        std::string name = now ? std::string("shot_now.ppm") : "shot_" + std::to_string(frame) + ".ppm";
        if (FILE* f = fopen(name.c_str(), "wb")) {
            fprintf(f, "P6\n%u %u\n255\n", d.Width, d.Height);
            std::vector<uint8_t> row(3 * d.Width);
            for (uint32_t y = 0; y < d.Height; ++y) {
                const uint8_t* src = static_cast<const uint8_t*>(lr.pBits) + size_t(y) * size_t(lr.Pitch);
                for (uint32_t x = 0; x < d.Width; ++x) {
                    row[3 * x] = src[4 * x + 2];
                    row[3 * x + 1] = src[4 * x + 1];
                    row[3 * x + 2] = src[4 * x];
                }
                fwrite(row.data(), 1, row.size(), f);
            }
            fclose(f);
            Log("screenshot %s (%ux%u)", name.c_str(), d.Width, d.Height);
        }
        sys->UnlockRect();
    } else {
        Log("screenshot of frame %u failed (format %d)", frame, int(d.Format));
    }
    if (sys) sys->Release();
    bb->Release();
}

// The window can go away under the render thread (Android destroys the surface when the app leaves the screen):
// GameSurface.surfaceDestroyed waits for a present in flight and holds presents back until the surface is back,
// as presenting or recreating the swap chain on a destroyed window crashes in the Vulkan loader. A skipped present
// just drops the frame.
std::mutex g_present_mutex;
bool g_surface_gone = false;  // under g_present_mutex

template <typename F>
HRESULT GuardedPresent(F present) {
    std::unique_lock<std::mutex> lock(g_present_mutex);
    if (g_surface_gone) {
        lock.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        return D3D_OK;
    }
    return present();
}

#ifdef __ANDROID__
// Waits up to `seconds` for the game's window (surface) to be on screen; true if it is.
bool WaitForWindow(int seconds) {
    for (int i = 0; i <= seconds * 10; ++i) {
        {
            std::lock_guard<std::mutex> lock(g_present_mutex);
            if (!g_surface_gone) return true;
        }
        if (i < seconds * 10) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

extern "C" JNIEXPORT jfloat JNICALL Java_com_witcherre_game_TouchControls_nativeFps(JNIEnv*, jclass) {
    return native::g_fps.load(std::memory_order_relaxed);
}
extern "C" JNIEXPORT jfloat JNICALL Java_com_witcherre_game_TouchControls_nativeFrameMs(JNIEnv*, jclass) {
    float fps = native::g_fps.load(std::memory_order_relaxed);
    return fps > 0 ? 1000.0f / fps : 0;
}
extern "C" JNIEXPORT jint JNICALL Java_com_witcherre_game_TouchControls_nativeMemoryMiB(JNIEnv*, jclass) {
    long pages = 0, resident = 0;
    if (FILE* f = fopen("/proc/self/statm", "r")) {
        if (fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0;
        fclose(f);
    }
    return jint(resident * (sysconf(_SC_PAGESIZE) / 1024) / 1024);
}
extern "C" JNIEXPORT void JNICALL Java_com_witcherre_game_TouchControls_nativeSetFpsLimit(JNIEnv*, jclass, jint fps) {
    native::g_fps_limit = fps;
    native::PerfHintTarget(fps);
}
extern "C" JNIEXPORT void JNICALL Java_com_witcherre_game_GameSurface_nativeSurfaceGone(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_present_mutex);
    g_surface_gone = true;
}
extern "C" JNIEXPORT void JNICALL Java_com_witcherre_game_GameSurface_nativeSurfaceReady(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_present_mutex);
    g_surface_gone = false;
}
#else
// Desktop: the window stays on screen.
bool WaitForWindow(int) { return true; }
#endif

// the game waits for the GPU at the end of a frame by calling GetData on an event query in a tight loop (millions of
// calls a second on the desktop). The answer is the same, but polling costs a whole core and battery on a phone:
// only the first miss of a streak flushes (D3DGETDATA_FLUSH makes DXVK submit), later misses yield the core and,
// for a longer wait, sleep a little.
// fake_gpu = <vendor hex>:<device hex>:<description> (WITCHERRE_FAKE_GPU): report another adapter to the game, to
// reproduce on the desktop what the game does with a phone GPU (its configuration scripts pick settings by vendor
// and device id).
M(IDirect3D9, GetAdapterIdentifier) {
    auto* id = reinterpret_cast<D3DADAPTER_IDENTIFIER9*>(Ptr<void>(Arg(c, 3)));
    HRESULT r = Host<IDirect3D9>(Arg(c, 0))->GetAdapterIdentifier(Arg(c, 1), Arg(c, 2), id);
    static const std::string fake = Setting("fake_gpu", "");
    if (SUCCEEDED(r) && !fake.empty()) {
        unsigned vendor = 0, device = 0;
        char desc[256] = {0};
        if (sscanf(fake.c_str(), "%x:%x:%255[^\n]", &vendor, &device, desc) >= 2) {
            id->VendorId = vendor;
            id->DeviceId = device;
            if (desc[0]) snprintf(id->Description, sizeof id->Description, "%s", desc);
        }
    }
    // The game's configuration scripts only know AMD, NVIDIA, Intel and S3 adapters (Config/VideoCards.txt): for any
    // other vendor (phone GPUs: ARM Mali, Qualcomm Adreno, Imagination) the script stops with "Unknown variable:
    // 'isCardFound'". Such adapters are reported as a mid-range card from that table, a Radeon HD 2600, so the game
    // finds a card and picks moderate settings.
    if (SUCCEEDED(r)) {
        // An explicit gpu_tier applies to any adapter (also known ones, e.g. to try the low settings on a PC).
        const bool forced = !Setting("gpu_tier", "").empty();
        switch (forced ? 0u : id->VendorId) {
            case 0x1002: case 0x10de: case 0x10b4: case 0x12d2: case 0x8086: case 0x5333: break;
            default: {
                // The card the game sees picks its graphics settings. Setting gpu_tier (the settings panel's "Game
                // graphics"): 0 = Radeon X1300 (low), 1 = Radeon HD 2600 (medium, default), 2 = Radeon HD 4850 (high).
                static const struct { uint32_t device; const char* name; } kTiers[] = {
                    {0x7142, "ATI Radeon X1300"}, {0x9588, "ATI Radeon HD 2600"}, {0x9442, "ATI Radeon HD 4850"}};
                int tier = SettingInt("gpu_tier", 1);
                if (tier < 0 || tier > 2) tier = 1;
                static bool logged = false;
                if (!logged) {
                    logged = true;
                    Log("d3d9: adapter \"%s\" (vendor %04x) is unknown to the game; reported as %s",
                        id->Description, unsigned(id->VendorId), kTiers[tier].name);
                }
                id->VendorId = 0x1002;
                id->DeviceId = kTiers[tier].device;
                snprintf(id->Description, sizeof id->Description, "%s", kTiers[tier].name);
            }
        }
    }
    if (SUCCEEDED(r)) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            Log("d3d9: adapter \"%s\" vendor %04x device %04x driver %s", id->Description, unsigned(id->VendorId),
                unsigned(id->DeviceId), id->Driver);
        }
    }
    Return(c, uint32_t(r), 4);
}

bool SkipOcclusionPass();
extern bool g_rt_is_occlusion;
// A/B variants for measurements in one scene (AbPoll below): the one named in the file ab_off is active.
enum AbMode { kAbNone, kAbAniso, kAbPrepass, kAbPost, kAbShadows, kAbEnv, kAbOccWait, kAbPrepassSmall };
extern int g_ab;
extern std::atomic<uint32_t> g_occ_pending, g_occ_pending_total, g_env_skipped, g_shadow_skipped;
// Occlusion queries. Only those begun while the dropped occlusion pass is bound get a made-up answer ("visible");
// the others (light coronas test their light's position against the depth buffer this way) keep their real result.
// With query_nowait, a result that is not ready yet is answered with that query's previous result, not "visible":
// "always visible" drew every lamp's glow through walls.
struct QueryState { bool faked = false; uint32_t last = 1000; };
std::mutex g_query_mutex;
std::unordered_map<IDirect3DQuery9*, QueryState> g_queries;
void QueryIssued(IDirect3DQuery9* q, uint32_t flags) {
    if (!(flags & D3DISSUE_BEGIN) || q->GetType() != D3DQUERYTYPE_OCCLUSION) return;
    std::lock_guard<std::mutex> lock(g_query_mutex);
    g_queries[q].faked = g_rt_is_occlusion && SkipOcclusionPass();
}
bool OcclusionHonest() {
#ifdef __ANDROID__
    return SettingInt("query_occlusion_honest", 1) != 0;
#else
    return SettingInt("query_occlusion_honest", 0) != 0;
#endif
}
M(IDirect3DQuery9, GetData) {
    static thread_local uint32_t misses = 0;
#ifdef __ANDROID__
    static const bool nowait = SettingInt("query_nowait", 1) != 0;
#else
    static const bool nowait = SettingInt("query_nowait", 0) != 0;
#endif
    auto* q = Host<IDirect3DQuery9>(Arg(c, 0));
    DWORD flags = Arg(c, 3);
    // A flush on the first miss is usually enough; if the event was not yet submitted then (e.g. right after a device
    // reset), DXVK would never submit it while the game spins here, so flush again now and then.
    if (misses > 0 && (misses & 63) != 0) flags &= ~D3DGETDATA_FLUSH;
    static const bool g_query_reuse_last = SettingInt("query_reuse_last", 0) != 0;
    const D3DQUERYTYPE type = q->GetType();
    QueryState* st = nullptr;
    if (type == D3DQUERYTYPE_OCCLUSION) {
        std::lock_guard<std::mutex> lock(g_query_mutex);
        st = &g_queries[q];  // node-based map: the pointer stays valid
        if (st->faked) {
            if (Arg(c, 1) && Arg(c, 2) >= 4) W32(Arg(c, 1), 1000u);
            Return(c, 0, 4);
            return;
        }
    }
    // Occlusion queries answered honestly (setting query_occlusion_honest, or the A/B variant "occwait"): "not
    // ready" goes back to the game, which then keeps its last visibility, as on a PC; the answer "visible" drew lamp
    // coronas through walls.
    // On by default on Android since 2026-11-13: on the desktop the engine polls each query about once a frame and
    // moves on when it is not ready (no spinning), so "not ready" costs nothing and the coronas stay behind walls.
    static const bool occ_honest_setting = OcclusionHonest();
    const bool occ_honest = type == D3DQUERYTYPE_OCCLUSION && (occ_honest_setting || g_ab == kAbOccWait);
    const bool wait_free = nowait && !occ_honest;
    HRESULT r;
    {
        MainWait w(kWaitQuery);
        r = q->GetData(Ptr<void>(Arg(c, 1)), Arg(c, 2), wait_free ? 0 : flags);
    }
    if (r == S_FALSE && occ_honest) { g_occ_pending.fetch_add(1, std::memory_order_relaxed); g_occ_pending_total.fetch_add(1, std::memory_order_relaxed); }
    if (r == S_OK && st && Arg(c, 1) && Arg(c, 2) >= 4) st->last = R32(Arg(c, 1));
    if (r == S_FALSE && wait_free) {
        // The game waits on these every frame, and a GPU round trip on a phone's driver costs far more than on the
        // desktop: the render thread sat here 92% of the time with the GPU idle. Answer at once: an event has
        // "passed", an occlusion query saw pixels. (Repeating the query's previous answer instead made the player's car
        // body vanish: the game reuses query objects for other things. Setting query_reuse_last = 1 to try it.)
        if ((type == D3DQUERYTYPE_EVENT || type == D3DQUERYTYPE_OCCLUSION) && Arg(c, 1) && Arg(c, 2) >= 4) {
            W32(Arg(c, 1), type == D3DQUERYTYPE_EVENT || !g_query_reuse_last ? (type == D3DQUERYTYPE_EVENT ? 1u : 1000u) : st->last);
            r = S_OK;
        }
    }
    if (r == S_FALSE) {
        ++misses;
        MainWait w(kWaitQuery);
        if (misses > 256) std::this_thread::sleep_for(std::chrono::microseconds(100));
        else if (misses > 16) std::this_thread::yield();
    } else {
        misses = 0;
    }
    Return(c, uint32_t(r), 4);
}

void RtLog();
void ApiLog(uint64_t frame);
void VulkanDriverConfirm();  // vulkan_driver.cpp
void GpuFrame(IDirect3DDevice9* dev, uint64_t frame);
// profile = 1: the engine's pause state, for the dialogues that freeze on a phone. Read-only; addresses are witcher.exe's.
// internal = CClientExoApp::m_pcExoApp, +0x4f0 pause bits, +0x4f4 CExoLinkedList of objects a pause leaves running,
// [[+0x48]+0x58]+0x2b8 the area's object count (BuildDialogPauseExclusionList picks the creatures out of that list).
// The player's own pause (Space) is bit 4, an open panel bit 8. The touch overlay offers the way back from the first.
std::atomic<bool> g_player_paused{false};
bool PlayerPaused() { return g_player_paused.load(std::memory_order_relaxed); }
static bool g_world_stands = false;  // paused or a full-screen panel; Present's thread only
static void PauseDiag() {
    static const bool on = SettingInt("profile", 0) != 0;
    auto next = [](uint32_t p, uint32_t off) { return p ? R32(p + off) : 0u; };
    const uint32_t in = next(next(next(0x00ee47c0u, 0), 0), 0x10);
    g_player_paused.store(in && (R8(in + 0x4f0) & 12) == 4, std::memory_order_relaxed);
    g_world_stands = in && (R8(in + 0x4f0) & 12);
    if (!in || !on) return;
    static uint32_t last = 0;
    static auto changed = std::chrono::steady_clock::now(), logged = changed;
    const uint32_t state = R8(in + 0x4f0);
    const auto now = std::chrono::steady_clock::now();
    if (state == last && (!state || now - logged < std::chrono::seconds(5))) return;
    Log("pause: state %u (was %u), area objects %u, left running %u, %.1f s since the last change", state, last,
        next(next(next(in, 0x48), 0x58), 0x2b8), next(next(next(in, 0x4f4), 0), 8),
        std::chrono::duration<double>(now - changed).count());
    if (state != last) changed = now;
    last = state;
    logged = now;
}
M(IDirect3DDevice9, Present) {
    ++g_present_count;
    PauseDiag();
#ifdef __ANDROID__
    // The game renders on its own thread, which is the busiest one: it belongs on the big cores and in the hint session.
    // Not earlier: threads inherit the pinning (DXVK's shader compilers would share those two or three cores).
    static thread_local bool joined = false;
    if (!joined) {
        joined = true;
        ::PinToBigCores(nullptr);
        PerfHintAddThread(int(gettid()));
    }
#endif
    PerfFrameTick();
    RtLog();
    uint64_t frame = g_frames.fetch_add(1, std::memory_order_relaxed) + 1;  // the watchdog's frame counter (main.cpp)
    ApiLog(frame);
    if (frame == 300) VulkanDriverConfirm();  // the chosen Vulkan driver and DXVK work on this phone
    // ADPF: how long this frame's work took (from the end of the previous Present to now, before any pacing sleep).
    static auto work_start = std::chrono::steady_clock::now();
    const int64_t work_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - work_start).count();
    PerfHintFrame(work_ns);
    {  // hitches (level loads): wall, CPU time and page faults of every frame over 200 ms
        static rusage last{};
        rusage u{};
        getrusage(RUSAGE_THREAD, &u);
        auto ms = [](const timeval& t) { return double(t.tv_sec) * 1e3 + double(t.tv_usec) / 1e3; };
        const double user = ms(u.ru_utime) - ms(last.ru_utime), sys = ms(u.ru_stime) - ms(last.ru_stime);
        if (work_ns > 200000000)
            Log("slow frame %llu: %.0f ms, %.0f ms of CPU (user %.0f, system %.0f), page faults %ld minor %ld major",
                (unsigned long long)frame, double(work_ns) / 1e6, user + sys, user, sys, u.ru_minflt - last.ru_minflt,
                u.ru_majflt - last.ru_majflt);
        last = u;
        PerfSlowFrame(frame, double(work_ns) / 1e6);
    }
    // fps_limit (witcherre.ini, the settings panel's presets; 60 on Android when unset, 0 = none): frames are paced to
    // at most that rate, which keeps a phone cooler (and its clocks up longer).
    {
        const int live = g_fps_limit.load(std::memory_order_relaxed);
        static const int saved = SettingInt("fps_limit", native::kDefaultFpsLimit);
        int limit = live >= 0 ? live : saved;
        // A standing world needs no more than 30 frames a second (touch devices; desktop benchmarks run behind the pause).
        if (TouchMode() && g_world_stands && (limit <= 0 || limit > 30)) limit = 30;
        static auto next = std::chrono::steady_clock::now();
        if (limit > 0) {
            auto now = std::chrono::steady_clock::now();
            if (now < next) {
                MainWait w(kWaitLimit);
                std::this_thread::sleep_until(next);
            }
            // The grid may lag one frame: a late frame is made up by the next one instead of moving the grid, so a game
            // running at about the limit does not lose frames to the sleep.
            const auto period = std::chrono::microseconds(1000000 / limit);
            next = std::max(next, now - period) + period;
        }
    }
    // FPS over the last second, for the on-screen counter (TouchControls.nativeFps).
    {
        static auto window = std::chrono::steady_clock::now();
        static uint64_t window_frame = 0;
        auto now = std::chrono::steady_clock::now();
        double secs = std::chrono::duration<double>(now - window).count();
        if (secs >= 1.0) {
            g_fps.store(float(double(frame - window_frame) / secs), std::memory_order_relaxed);
            window = now;
            window_frame = frame;
            ::FollowCpuLimits();
        }
    }
    // A perf line every 10 s: frames per second and the frame count it was measured at.
    {
        static auto last = std::chrono::steady_clock::now();
        static uint64_t last_frame = 0;
        auto now = std::chrono::steady_clock::now();
        double secs = std::chrono::duration<double>(now - last).count();
        if (secs >= 10.0) {
            // Is the frame CPU-bound? CPU time of this (the render) thread and of the whole process per frame: a
            // render thread near 100% busy means the GPU is not what limits the frame rate.
            static double last_thread = 0, last_proc = 0;
            timespec ts{};
            clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
            const double thread_s = double(ts.tv_sec) + double(ts.tv_nsec) / 1e9;
            clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
            const double proc_s = double(ts.tv_sec) + double(ts.tv_nsec) / 1e9;
            const double frames = double(frame - last_frame ? frame - last_frame : 1);
            Log("perf: render thread %.1f ms of CPU a frame (%.0f%% busy), all threads %.1f ms a frame (%.2f cores), last frame's work %.1f ms",
                (thread_s - last_thread) * 1000.0 / frames, 100.0 * (thread_s - last_thread) / secs,
                (proc_s - last_proc) * 1000.0 / frames, (proc_s - last_proc) / secs, double(work_ns) / 1e6);
            last_thread = thread_s;
            last_proc = proc_s;
            Log("perf: frame %llu, %.1f fps, lock copies %llu MB in %llu locks, %llu ms, occlusion not ready %u, cube-face draws dropped %u, shadow draws dropped %u", (unsigned long long)frame, double(frame - last_frame) / secs,
                (unsigned long long)(g_shadow_bytes.exchange(0) >> 20), (unsigned long long)g_shadow_calls.exchange(0), (unsigned long long)(g_shadow_ns.exchange(0) / 1000000),
                g_occ_pending_total.exchange(0), g_env_skipped.exchange(0), g_shadow_skipped.exchange(0));
            PerfReport(frames);
            last = now;
            last_frame = frame;
        }
    }
    if (!g_graves.empty()) DrainGraves(false);
    auto* dev = Host<IDirect3DDevice9>(Arg(c, 0));
    LazyDsPoll(dev);
    AbPoll(frame);
    EnvFrameReset();
    ::PinDxvkThreads();
#ifdef WITCHERRE_PGO_GEN
    {  // PGO=gen: the profile goes to files/witcher.profraw every 60 s (an Android app is killed, never exits)
        static auto last = std::chrono::steady_clock::now();
        if (std::chrono::steady_clock::now() - last > std::chrono::seconds(60)) {
            last = std::chrono::steady_clock::now();
            int r = __llvm_profile_write_file();
            Log("pgo: profile written (%d)", r);
        }
    }
#endif
    MaybeScreenshot(dev);
    GpuFrame(dev, frame);
    RECT bars;
    const RECT* dst = Ptr<RECT>(Arg(c, 2));
    int bx, by, bw, bh;
    if (!dst && PresentRect(&bx, &by, &bw, &bh)) {  // a 16:9 frame in a wider window (user32.cpp)
        bars = {bx, by, bx + bw, by + bh};
        dst = &bars;
    }
    HRESULT hr = GuardedPresent([&] {
        MainWait w(kWaitPresent);
        return dev->Present(Ptr<RECT>(Arg(c, 1)), dst, nullptr, nullptr);
    });
    work_start = std::chrono::steady_clock::now();  // waiting for the GPU or the screen in Present is not work
    Return(c, uint32_t(hr), 5);
}
// Sampler state passes through; the first 200000 calls are tallied once to log the filtering the engine asks for
// (anisotropy and mip filtering are what a phone GPU pays for).
M(IDirect3DDevice9, SetSamplerState) {
    static std::atomic<uint32_t> calls{0};
    static std::atomic<uint32_t> aniso[17], minf[4], mipf[4];
    const DWORD type = Arg(c, 2), value = Arg(c, 3);
    if (uint32_t n = calls.fetch_add(1); n < 200000) {
        if (type == D3DSAMP_MAXANISOTROPY) ++aniso[value > 16 ? 16 : value];
        if (type == D3DSAMP_MINFILTER) ++minf[value & 3];
        if (type == D3DSAMP_MIPFILTER) ++mipf[value & 3];
        if (n == 199999) {
            std::string a;
            for (int i = 0; i <= 16; ++i)
                if (aniso[i]) a += " " + std::to_string(i) + "x:" + std::to_string(aniso[i].load());
            Log("samplers: max anisotropy%s | min filter none/point/linear/aniso %u/%u/%u/%u | mip %u/%u/%u/%u",
                a.c_str(), minf[0].load(), minf[1].load(), minf[2].load(), minf[3].load(), mipf[0].load(),
                mipf[1].load(), mipf[2].load(), mipf[3].load());
        }
    }
    // max_aniso (default 16 = as the game asks): cap on anisotropic filtering, which the game sets to 16x on about
    // half its samplers; the A/B variant "aniso" caps it at 2.
    static const DWORD max_aniso = DWORD(SettingInt("max_aniso", 16));
    DWORD v = value;
    if (type == D3DSAMP_MAXANISOTROPY) {
        DWORD cap = g_ab == 1 ? 2 : max_aniso;
        if (v > cap) v = cap;
    }
    Return(c, uint32_t(Host<IDirect3DDevice9>(Arg(c, 0))->SetSamplerState(Arg(c, 1), D3DSAMPLERSTATETYPE(type), v)), 4);
}
// The engine's worker threads poll this before every buffer lock; DXVK answers D3D_OK for a windowed device but
// takes the device lock first, so the polls queue up behind the render thread's draws and presents.
M(IDirect3DDevice9, TestCooperativeLevel) { Return(c, uint32_t(D3D_OK), 1); }
M(IDirect3DSwapChain9, Present) {
    auto* sc = Host<IDirect3DSwapChain9>(Arg(c, 0));
    HRESULT hr = GuardedPresent([&] { return sc->Present(Ptr<RECT>(Arg(c, 1)), Ptr<RECT>(Arg(c, 2)), nullptr, nullptr,
                                                         Arg(c, 5)); });
    Return(c, uint32_t(hr), 6);
}
M(IDirect3DSwapChain9, GetPresentParameters) {
    D3DPRESENT_PARAMETERS pp;
    HRESULT hr = Host<IDirect3DSwapChain9>(Arg(c, 0))->GetPresentParameters(&pp);
    ToGuest(pp, Arg(c, 1));
    Return(c, uint32_t(hr), 2);
}

// GetContainer(riid, void**): the container is a texture or the device.
template <typename T>
void GetContainerImpl(Ctx* c) {
    const GUID& riid = *Ptr<GUID>(Arg(c, 1));
    void* p = nullptr;
    HRESULT hr = Host<T>(Arg(c, 0))->GetContainer(riid, &p);
    uint32_t g = 0;
    if (SUCCEEDED(hr)) {
        if (riid == __uuidof(IDirect3DTexture9)) g = Wrap(static_cast<IDirect3DTexture9*>(p));
        else if (riid == __uuidof(IDirect3DCubeTexture9)) g = Wrap(static_cast<IDirect3DCubeTexture9*>(p));
        else if (riid == __uuidof(IDirect3DVolumeTexture9)) g = Wrap(static_cast<IDirect3DVolumeTexture9*>(p));
        else if (riid == __uuidof(IDirect3DBaseTexture9)) g = Wrap(static_cast<IDirect3DBaseTexture9*>(p));
        else if (riid == __uuidof(IDirect3DDevice9)) g = Wrap(static_cast<IDirect3DDevice9*>(p));
        else Log("d3d9: GetContainer for an unsupported interface");
    }
    W32(Arg(c, 2), g);
    Return(c, uint32_t(hr), 3);
}
M(IDirect3DSurface9, GetContainer) { GetContainerImpl<IDirect3DSurface9>(c); }
M(IDirect3DVolume9, GetContainer) { GetContainerImpl<IDirect3DVolume9>(c); }

M(IDirect3DSurface9, GetDesc) {
    auto* s = Host<IDirect3DSurface9>(Arg(c, 0));
    auto* d = Ptr<D3DSURFACE_DESC>(Arg(c, 1));
    HRESULT hr = s->GetDesc(d);
    if (const SurfaceLevel* l = AdaptedSurface(s); l && SUCCEEDED(hr))
        if (const TexAdapt* ad = AdaptOf(l->texture)) AdaptDesc(*ad, l->level, d);
    Return(c, uint32_t(hr), 2);
}
// The game also copies DXT blocks from texture to texture through surfaces of its own (FUN_0053f000, outside a D3DX
// load): those of a decoded texture are locked in the guest's format too. -> the texture (no reference kept) and level.
static void* GamesDecodedSurface(Ctx* c, IDirect3DSurface9* s, TexAdapt* a, UINT* level) {
    IDirect3DTexture9* t = nullptr;
    if (R32(c->esp) >= 0x10000000u || !g_decode_dxt ||
        FAILED(s->GetContainer(__uuidof(IDirect3DTexture9), reinterpret_cast<void**>(&t))) || !t)
        return nullptr;
    t->Release();
    const TexAdapt* found = AdaptOf(t);
    if (!found || !found->decode || found->skip) return nullptr;
    *a = *found;
    D3DSURFACE_DESC d;
    s->GetDesc(&d);
    for (*level = 0; (std::max(a->width, a->height) >> *level) > std::max(d.Width, d.Height);) ++*level;
    return t;
}

M(IDirect3DSurface9, LockRect) {
    auto* s = Host<IDirect3DSurface9>(Arg(c, 0));
    const RECT* rect = Ptr<RECT>(Arg(c, 2));
    if (const SurfaceLevel* l = AdaptedSurface(s)) {
        if (const TexAdapt* a = AdaptOf(l->texture)) {
            TexAdapt copy = *a;
            HRESULT hr = AdaptedLockRect(l->texture, l->level, copy, l->level, rect, Arg(c, 3), Arg(c, 1),
                                         [&](UINT, D3DLOCKED_RECT* lr) { return s->LockRect(lr, rect, Arg(c, 3)); });
            Return(c, uint32_t(hr), 4);
            return;
        }
    }
    TexAdapt own;
    UINT level;
    if (void* t = GamesDecodedSurface(c, s, &own, &level)) {
        const DWORD flags = Arg(c, 3);
        HRESULT hr = AdaptedLockRect(t, level, own, level, rect, flags, Arg(c, 1),
                                     [&](UINT, D3DLOCKED_RECT* lr) { return s->LockRect(lr, rect, flags); });
        if (SUCCEEDED(hr) && (flags & D3DLOCK_READONLY)) {
            std::lock_guard<std::recursive_mutex> lock(g_mutex);
            g_adapted_locks[{t, level}].discard = true;
        }
        Return(c, uint32_t(hr), 4);
        return;
    }
    D3DLOCKED_RECT lr;
    HRESULT hr;
    {
        MainWait w(kWaitLock);
        hr = s->LockRect(&lr, rect, Arg(c, 3));
    }
    D3DSURFACE_DESC desc;
    s->GetDesc(&desc);
    LockRectCommon(c, s, 0, hr, lr, desc, rect, Arg(c, 3), Arg(c, 1), 4);
}
M(IDirect3DSurface9, UnlockRect) {
    auto* s = Host<IDirect3DSurface9>(Arg(c, 0));
    bool host_locked = true;
    if (const SurfaceLevel* l = AdaptedSurface(s); l && AdaptedUnlock(l->texture, l->level, &host_locked)) {
        Return(c, host_locked ? uint32_t(s->UnlockRect()) : 0u, 1);
        return;
    }
    TexAdapt own;
    UINT level;
    if (void* t = GamesDecodedSurface(c, s, &own, &level); t && AdaptedUnlock(t, level, &host_locked)) {
        Return(c, uint32_t(s->UnlockRect()), 1);
        return;
    }
    ShadowUnlock(s, 0);
    Return(c, uint32_t(s->UnlockRect()), 1);
}
M(IDirect3DSurface9, GetDC) { Return(c, uint32_t(D3DERR_INVALIDCALL), 2); }
M(IDirect3DSurface9, ReleaseDC) { Return(c, uint32_t(D3DERR_INVALIDCALL), 2); }

M(IDirect3DDevice9, CreateTexture) {
    // (this, Width, Height, Levels, Usage, Format, Pool, ppTexture, pSharedHandle)
    UINT w = Arg(c, 1), h = Arg(c, 2), levels = Arg(c, 3);
    DWORD usage = Arg(c, 4);
    D3DFORMAT format = D3DFORMAT(Arg(c, 5));
    // Experiment (setting rt_r32f_format, a D3DFORMAT number): another format for R32F render targets.
    static const int r32f_as = SettingInt("rt_r32f_format", 0);
    if (r32f_as && (usage & D3DUSAGE_RENDERTARGET) && format == D3DFMT_R32F) format = D3DFORMAT(r32f_as);
    // The refraction copies (StretchRect of the A8R8G8B8 scene into an R5G6B5 render target, twice a frame): same
    // format as the source lets DXVK copy instead of a converting blit pass. Setting rt_r5g6b5_format (0 = keep).
    static const int r565_as = SettingInt("rt_r5g6b5_format", int(D3DFMT_A8R8G8B8));
    if (r565_as && (usage & D3DUSAGE_RENDERTARGET) && format == D3DFMT_R5G6B5) {
        Log("d3d9: R5G6B5 render target %ux%u created as format %d", w, h, r565_as);
        format = D3DFORMAT(r565_as);
    }
    TexAdapt a = PlanTexture(w, h, levels, usage, format);
    static const bool trace_tex = getenv("WITCHERRE_TRACE_D3D") != nullptr;
    if (trace_tex) Log("CreateTexture %ux%u levels %u usage %x fmt %x pool %u (from %08x)", w, h, levels, usage, unsigned(format), Arg(c, 6), R32(c->esp));
    IDirect3DTexture9* tex = nullptr;
    HRESULT hr = Host<IDirect3DDevice9>(Arg(c, 0))->CreateTexture(
        w >> a.skip, h >> a.skip, levels ? levels - a.skip : 0, usage, a.decode ? a.decode_format : format,
        D3DPOOL(Arg(c, 6)), &tex, nullptr);
    if (SUCCEEDED(hr) && (a.skip || a.decode)) {
        std::lock_guard<std::recursive_mutex> lock(g_mutex);
        g_adapt[tex] = a;
    }
    W32(Arg(c, 7), SUCCEEDED(hr) ? Wrap(tex) : 0);
    Return(c, uint32_t(hr), 9);
}
M(IDirect3DDevice9, CreateCubeTexture) {
    // (this, EdgeLength, Levels, Usage, Format, Pool, ppCubeTexture, pSharedHandle)
    UINT edge = Arg(c, 1), levels = Arg(c, 2);
    DWORD usage = Arg(c, 3);
    D3DFORMAT format = D3DFORMAT(Arg(c, 4));
    TexAdapt a = PlanTexture(edge, edge, levels, usage, format);
    IDirect3DCubeTexture9* tex = nullptr;
    HRESULT hr = Host<IDirect3DDevice9>(Arg(c, 0))->CreateCubeTexture(
        edge >> a.skip, levels ? levels - a.skip : 0, usage, a.decode ? a.decode_format : format, D3DPOOL(Arg(c, 5)),
        &tex, nullptr);
    if (SUCCEEDED(hr) && (a.skip || a.decode)) {
        std::lock_guard<std::recursive_mutex> lock(g_mutex);
        g_adapt[tex] = a;
    }
    W32(Arg(c, 6), SUCCEEDED(hr) ? Wrap(tex) : 0);
    Return(c, uint32_t(hr), 8);
}
M(IDirect3D9, CheckDeviceFormat) {
    // (this, Adapter, DeviceType, AdapterFormat, Usage, RType, CheckFormat): DXT is always available when decoded.
    D3DFORMAT check = D3DFORMAT(Arg(c, 6));
    HRESULT hr = Host<IDirect3D9>(Arg(c, 0))->CheckDeviceFormat(Arg(c, 1), D3DDEVTYPE(Arg(c, 2)),
                                                              D3DFORMAT(Arg(c, 3)), Arg(c, 4),
                                                              D3DRESOURCETYPE(Arg(c, 5)), check);
    if (FAILED(hr) && g_decode_dxt && IsDxt(check) && !(Arg(c, 4) & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL))) {
        hr = D3D_OK;
    }
    Return(c, uint32_t(hr), 7);
}
M(IDirect3DTexture9, GetLevelCount) {
    auto* t = Host<IDirect3DTexture9>(Arg(c, 0));
    const TexAdapt* a = AdaptOf(t);
    Return(c, t->GetLevelCount() + (a ? a->skip : 0), 1);
}
M(IDirect3DCubeTexture9, GetLevelCount) {
    auto* t = Host<IDirect3DCubeTexture9>(Arg(c, 0));
    const TexAdapt* a = AdaptOf(t);
    Return(c, t->GetLevelCount() + (a ? a->skip : 0), 1);
}
M(IDirect3DTexture9, GetLevelDesc) {
    auto* t = Host<IDirect3DTexture9>(Arg(c, 0));
    UINT level = Arg(c, 1);
    const TexAdapt* a = AdaptOf(t);
    D3DSURFACE_DESC* d = Ptr<D3DSURFACE_DESC>(Arg(c, 2));
    HRESULT hr = t->GetLevelDesc(a && level >= a->skip ? level - a->skip : a ? 0 : level, d);
    if (SUCCEEDED(hr) && a) AdaptDesc(*a, level, d);
    Return(c, uint32_t(hr), 3);
}
M(IDirect3DCubeTexture9, GetLevelDesc) {
    auto* t = Host<IDirect3DCubeTexture9>(Arg(c, 0));
    UINT level = Arg(c, 1);
    const TexAdapt* a = AdaptOf(t);
    D3DSURFACE_DESC* d = Ptr<D3DSURFACE_DESC>(Arg(c, 2));
    HRESULT hr = t->GetLevelDesc(a && level >= a->skip ? level - a->skip : a ? 0 : level, d);
    if (SUCCEEDED(hr) && a) AdaptDesc(*a, level, d);
    Return(c, uint32_t(hr), 3);
}
// Surfaces of adapted textures: the nearest host level (dropped levels map to the top host level).
M(IDirect3DTexture9, GetSurfaceLevel) {
    auto* t = Host<IDirect3DTexture9>(Arg(c, 0));
    const TexAdapt* a = AdaptOf(t);
    UINT level = Arg(c, 1);
    IDirect3DSurface9* surf = nullptr;
    HRESULT hr = t->GetSurfaceLevel(a ? (level >= a->skip ? level - a->skip : 0) : level, &surf);
    // shortcut: not with dropped mip levels (phones under 7 GB), where levels share one host surface; unverified there.
    if (SUCCEEDED(hr) && a && a->decode && !a->skip && t_dxt_surfaces) {
        t_surfaces.erase(std::remove_if(t_surfaces.begin(), t_surfaces.end(),
                                        [&](const SurfaceLevel& s) { return s.surface == surf; }), t_surfaces.end());
        t_surfaces.push_back({surf, t, level});
    }
    W32(Arg(c, 2), SUCCEEDED(hr) ? Wrap(surf) : 0);
    Return(c, uint32_t(hr), 3);
}
M(IDirect3DCubeTexture9, GetCubeMapSurface) {
    auto* t = Host<IDirect3DCubeTexture9>(Arg(c, 0));
    const TexAdapt* a = AdaptOf(t);
    UINT level = Arg(c, 2);
    IDirect3DSurface9* surf = nullptr;
    HRESULT hr = t->GetCubeMapSurface(D3DCUBEMAP_FACES(Arg(c, 1)), a ? (level >= a->skip ? level - a->skip : 0) : level,
                                      &surf);
    W32(Arg(c, 3), SUCCEEDED(hr) ? Wrap(surf) : 0);
    Return(c, uint32_t(hr), 4);
}
M(IDirect3DTexture9, LockRect) {
    // (this, Level, pLockedRect, pRect, Flags)
    auto* t = Host<IDirect3DTexture9>(Arg(c, 0));
    uint32_t level = Arg(c, 1);
    const RECT* rect = Ptr<RECT>(Arg(c, 3));
    if (const TexAdapt* a = AdaptOf(t)) {
        TexAdapt copy = *a;
        HRESULT hr = AdaptedLockRect(t, level, copy, level, rect, Arg(c, 4), Arg(c, 2),
                                     [&](UINT host_level, D3DLOCKED_RECT* lr) {
                                         MainWait w(kWaitLock);
                                         return t->LockRect(host_level, lr, rect, Arg(c, 4));
                                     });
        Return(c, uint32_t(hr), 5);
        return;
    }
    D3DLOCKED_RECT lr;
    HRESULT hr;
    {
        MainWait w(kWaitLock);
        hr = t->LockRect(level, &lr, rect, Arg(c, 4));
    }
    D3DSURFACE_DESC desc;
    t->GetLevelDesc(level, &desc);
    LockRectCommon(c, t, level, hr, lr, desc, rect, Arg(c, 4), Arg(c, 2), 5);
}
M(IDirect3DTexture9, UnlockRect) {
    auto* t = Host<IDirect3DTexture9>(Arg(c, 0));
    uint32_t level = Arg(c, 1);
    const TexAdapt* a = AdaptOf(t);
    bool host_locked = true;
    if (a && AdaptedUnlock(t, level, &host_locked)) {
        Return(c, host_locked ? uint32_t(t->UnlockRect(level - a->skip)) : 0u, 2);
        return;
    }
    ShadowUnlock(t, level);
    Return(c, uint32_t(t->UnlockRect(a ? level - a->skip : level)), 2);
}
M(IDirect3DCubeTexture9, LockRect) {
    // (this, FaceType, Level, pLockedRect, pRect, Flags)
    auto* t = Host<IDirect3DCubeTexture9>(Arg(c, 0));
    uint32_t face = Arg(c, 1), level = Arg(c, 2);
    const RECT* rect = Ptr<RECT>(Arg(c, 4));
    if (const TexAdapt* a = AdaptOf(t)) {
        TexAdapt copy = *a;
        HRESULT hr = AdaptedLockRect(t, face * 64 + level, copy, level, rect, Arg(c, 5), Arg(c, 3),
                                     [&](UINT host_level, D3DLOCKED_RECT* lr) {
                                         MainWait w(kWaitLock);
                                         return t->LockRect(D3DCUBEMAP_FACES(face), host_level, lr, rect, Arg(c, 5));
                                     });
        Return(c, uint32_t(hr), 6);
        return;
    }
    D3DLOCKED_RECT lr;
    HRESULT hr;
    {
        MainWait w(kWaitLock);
        hr = t->LockRect(D3DCUBEMAP_FACES(face), level, &lr, rect, Arg(c, 5));
    }
    D3DSURFACE_DESC desc;
    t->GetLevelDesc(level, &desc);
    LockRectCommon(c, t, face * 64 + level, hr, lr, desc, rect, Arg(c, 5), Arg(c, 3), 6);
}
M(IDirect3DCubeTexture9, UnlockRect) {
    auto* t = Host<IDirect3DCubeTexture9>(Arg(c, 0));
    uint32_t face = Arg(c, 1), level = Arg(c, 2);
    const TexAdapt* a = AdaptOf(t);
    bool host_locked = true;
    if (a && AdaptedUnlock(t, face * 64 + level, &host_locked)) {
        Return(c, host_locked ? uint32_t(t->UnlockRect(D3DCUBEMAP_FACES(face), level - a->skip)) : 0u, 3);
        return;
    }
    ShadowUnlock(t, face * 64 + level);
    Return(c, uint32_t(t->UnlockRect(D3DCUBEMAP_FACES(face), a ? level - a->skip : level)), 3);
}

// D3DLOCKED_BOX in guest memory: {INT RowPitch; INT SlicePitch; void* pBits} (12 bytes).
void LockBoxCommon(Ctx* c, void* object, uint32_t sub, HRESULT hr, const D3DLOCKED_BOX& lb, uint32_t depth,
                   DWORD flags, uint32_t out, int args) {
    if (SUCCEEDED(hr)) {
        W32(out, uint32_t(lb.RowPitch));
        W32(out + 4, uint32_t(lb.SlicePitch));
        W32(out + 8, ShadowLock(object, sub, lb.pBits, uint32_t(lb.SlicePitch) * depth, flags));
    }
    Return(c, uint32_t(hr), args);
}
M(IDirect3DVolumeTexture9, LockBox) {
    auto* t = Host<IDirect3DVolumeTexture9>(Arg(c, 0));
    uint32_t level = Arg(c, 1);
    const D3DBOX* box = Ptr<D3DBOX>(Arg(c, 3));
    D3DLOCKED_BOX lb;
    HRESULT hr = t->LockBox(level, &lb, box, Arg(c, 4));
    D3DVOLUME_DESC desc;
    t->GetLevelDesc(level, &desc);
    LockBoxCommon(c, t, level, hr, lb, box ? box->Back - box->Front : desc.Depth, Arg(c, 4), Arg(c, 2), 5);
}
M(IDirect3DVolumeTexture9, UnlockBox) {
    auto* t = Host<IDirect3DVolumeTexture9>(Arg(c, 0));
    ShadowUnlock(t, Arg(c, 1));
    Return(c, uint32_t(t->UnlockBox(Arg(c, 1))), 2);
}
M(IDirect3DVolume9, LockBox) {
    auto* v = Host<IDirect3DVolume9>(Arg(c, 0));
    const D3DBOX* box = Ptr<D3DBOX>(Arg(c, 2));
    D3DLOCKED_BOX lb;
    HRESULT hr = v->LockBox(&lb, box, Arg(c, 3));
    D3DVOLUME_DESC desc;
    v->GetDesc(&desc);
    LockBoxCommon(c, v, 0, hr, lb, box ? box->Back - box->Front : desc.Depth, Arg(c, 3), Arg(c, 1), 4);
}
M(IDirect3DVolume9, UnlockBox) {
    auto* v = Host<IDirect3DVolume9>(Arg(c, 0));
    ShadowUnlock(v, 0);
    Return(c, uint32_t(v->UnlockBox()), 1);
}

template <typename T, typename Desc>
void BufferLock(Ctx* c) {
    auto* b = Host<T>(Arg(c, 0));
    uint32_t offset = Arg(c, 1), size = Arg(c, 2), out = Arg(c, 3);
    DWORD flags = Arg(c, 4);
    void* p = nullptr;
    HRESULT hr;
    {
        MainWait w(kWaitLock);
        hr = b->Lock(offset, size, &p, flags);
    }
    if (SUCCEEDED(hr)) {
        Desc d;
        b->GetDesc(&d);
        uint32_t reach = d.Size > offset ? d.Size - offset : size;
        if (!size) size = reach;
        W32(out, ShadowLock(b, 0, p, size, flags, reach));
    }
    Return(c, uint32_t(hr), 5);
}
template <typename T>
void BufferUnlock(Ctx* c) {
    auto* b = Host<T>(Arg(c, 0));
    ShadowUnlock(b, 0);
    Return(c, uint32_t(b->Unlock()), 1);
}
M(IDirect3DVertexBuffer9, Lock) { BufferLock<IDirect3DVertexBuffer9, D3DVERTEXBUFFER_DESC>(c); }
M(IDirect3DVertexBuffer9, Unlock) { BufferUnlock<IDirect3DVertexBuffer9>(c); }
M(IDirect3DIndexBuffer9, Lock) { BufferLock<IDirect3DIndexBuffer9, D3DINDEXBUFFER_DESC>(c); }
M(IDirect3DIndexBuffer9, Unlock) { BufferUnlock<IDirect3DIndexBuffer9>(c); }

#undef M

// Debug (setting rt_stats = 1): draws and primitives per render target size and format, logged every 5 s; setting
// skip_rt = <w>x<h> drops the draws into targets of that size, to measure what a pass costs on the GPU.
struct RtStat { uint64_t draws = 0, prims = 0, sets = 0; };
std::map<std::string, RtStat> g_rt_stats;
std::string g_rt_key = "backbuffer";
uint32_t g_cur_ps = 0, g_cur_vs = 0;
std::set<uint32_t> g_skip_ps;
std::map<uint32_t, RtStat> g_ps_stats, g_vs_stats;  // the depth pass, by shader
// A trivial pixel shader (mov oC0, (1,0,0,0)) that the R32F depth pass uses for ~17 draws of 180 triangles. Those draws
// took ~1.3 s of a 1.4 s frame on Mali-G78; the same frame runs at 27 fps on an Intel HD 520, and without them the
// mission does 22+ fps and looks the same. The shader itself is free, so it is what they draw (why: not known yet).
// They are dropped on Android (setting skip_depth_ps = 0 keeps them).
const uint32_t kSlowDepthPs[] = {0xf01be99e};
std::vector<uint32_t> g_slow_handles;
std::vector<uint32_t> g_skip_handles;  // skip_ps
bool g_cur_ps_skip = false;
std::map<uint32_t, uint32_t> g_shader_hash;  // guest handle -> FNV of the bytecode: handles change between runs
// Setting dump_shaders = 1: every shader's bytecode goes to shaders/<ps|vs>_<hash>.bin and its handle to the log.
void ShaderCreated(bool pixel, uint32_t handle, uint32_t code) {
    uint32_t h = 2166136261u, n = 0;
    for (; n < 65536; ++n) {
        uint32_t t = R32(code + n * 4);
        h = (h ^ t) * 16777619u;
        if (t == 0x0000ffffu) { ++n; break; }
    }
    g_shader_hash[handle] = h;
    for (uint32_t slow : kSlowDepthPs)
        if (pixel && slow == h) g_slow_handles.push_back(handle);
    // skip_ps = hex hashes (comma separated): pixel shaders whose draws are dropped in every pass (a shader found
    // to stall the GPU for seconds by the GPU profiler's per-draw drill-down)
    static const std::vector<uint32_t> skip = [] {
        std::vector<uint32_t> v;
        std::string list = Setting("skip_ps", "");
        for (size_t i = 0; i < list.size();) {
            size_t j = list.find_first_of(", ", i);
            if (j == std::string::npos) j = list.size();
            if (j > i) v.push_back(uint32_t(strtoul(list.substr(i, j - i).c_str(), nullptr, 16)));
            i = j + 1;
        }
        return v;
    }();
    for (uint32_t k : skip)
        if (pixel && k == h) { g_skip_handles.push_back(handle); Log("shader: pixel shader %08x (handle %08x) is dropped (skip_ps)", h, handle); }
    static const bool dump = SettingInt("dump_shaders", 0) != 0;
    if (!dump) return;
    mkdir("shaders", 0775);
    char name[64];
    snprintf(name, sizeof name, "shaders/%s_%08x.bin", pixel ? "ps" : "vs", h);
    if (FILE* f = fopen(name, "wb")) {
        fwrite(G(code), 4, n, f);
        fclose(f);
    }
    Log("shader %s handle %08x hash %08x, %u tokens", pixel ? "ps" : "vs", handle, h, n);
}
// A/B switch for measurements in one scene (Pixel 6 runs differ by +-30% between starts): the file ab_off in the
// working directory names the variant that is active now; it is read every 2 s, and each switch logs the fps of the
// interval before it ("ab: ..."). Variants: aniso (no anisotropic filtering),
// prepass (R32F depth pre-pass draws dropped), post (every target of at most 640 wide dropped), shadows (shadow map
// draws dropped), env (one environment cube face a frame), occwait (honest occlusion queries).
std::atomic<uint32_t> g_occ_pending{0}, g_occ_pending_total{0}, g_env_skipped{0}, g_shadow_skipped{0};  // occlusion results not ready when asked (honest mode)
int g_ab = kAbNone;
bool g_rt_is_small = false;   // a target of at most 640 wide that is not a shadow map's dummy (HDR, bloom, cube faces)
bool g_rt_is_shadow = false;  // the 32x32 dummy colour target with a D16 shadow map of 512+ bound: a shadow map pass
uint64_t g_ab_frame = 0;
bool g_cur_ps_slow = false, g_rt_is_depth = false, g_rt_is_occlusion = false, g_rt_is_32 = false, g_ds_is_big = false;
D3DSURFACE_DESC g_rt_desc;  // the bound colour target 0 (Width 0: none)
D3DSURFACE_DESC g_ds_desc;  // the bound depth buffer (Width 0: none)
// Environment cube maps. Every frame the engine renders its two reflection cube maps (128x128 and 32x32, 6 faces each,
// 3 draws a face with a Clear): 12 of the ~38 render passes of a frame, and on Mali a pass costs ~0.5 ms whatever its
// size (~6.5 ms, a fifth of the GPU frame). Setting env_faces_per_frame (Android default 1, desktop 6 = all): only that
// many faces of each cube are drawn in a frame, round-robin, so a cube is refreshed every 6/N frames; the other faces
// keep their previous content (their draws and clears are dropped). Sky and distant scenery in a reflection change
// slowly, so a refresh every 0.1-0.2 s is not visible.
bool g_rt_is_env = false;    // colour target 0 is a face of a cube texture
bool g_rt_env_skip = false;  // ... and that face is not drawn this frame
std::unordered_map<void*, uint32_t> g_env_binds;  // cube texture -> faces bound this frame (render thread only)
int EnvFacesPerFrame() {
#ifdef __ANDROID__
    static const int n = SettingInt("env_faces_per_frame", 1);
#else
    static const int n = SettingInt("env_faces_per_frame", 6);
#endif
    return g_ab == kAbEnv ? 1 : (n < 1 ? 1 : n);
}
bool IsCubeFace(IDirect3DSurface9* s, IDirect3DCubeTexture9** cube_out = nullptr) {
    if (!s) return false;
    IDirect3DCubeTexture9* cube = nullptr;  // DXVK: a cube face's container is its cube texture, other surfaces answer no
    if (FAILED(s->GetContainer(__uuidof(IDirect3DCubeTexture9), reinterpret_cast<void**>(&cube))) || !cube) return false;
    cube->Release();  // the texture stays alive: it is the bound render target
    if (cube_out) *cube_out = cube;
    return true;
}
// The derived pass flags, from colour target 0 and the depth buffer (set in either order by the engine).
void RtClassify() {
    g_rt_is_32 = g_rt_desc.Width == 32 && g_rt_desc.Height == 32;
    g_rt_is_occlusion = g_rt_is_32 && !g_ds_is_big;
    g_rt_is_shadow = g_rt_is_32 && g_ds_desc.Format == D3DFMT_D16 && g_ds_desc.Width >= 512;
    g_rt_is_small = g_rt_desc.Width != 0 && g_rt_desc.Width <= 640 && !g_rt_is_shadow;
}
// The 32x32 target takes the occlusion test draws: 2500 draws and 2 million triangles a frame, 20 -> 33 fps without them.
// Dropped on Android; the queries then always report "visible" (GetData), so nothing is culled by mistake.
// The same 32x32 target is also the dummy colour buffer of the shadow map passes (depth 512x512 / 1024x1024 D16):
// those must be drawn, or the shadow maps stay cleared and light shines through walls.
bool SkipOcclusionPass() {
#ifdef __ANDROID__
    static const bool on = SettingInt("skip_occlusion_pass", 1) != 0;
#else
    static const bool on = SettingInt("skip_occlusion_pass", 0) != 0;
#endif
    return on;
}
void PsChanged(uint32_t handle) {
    g_cur_ps = handle;
#ifdef __ANDROID__
    static const bool on = SettingInt("skip_depth_ps", 1) != 0;
#else
    static const bool on = SettingInt("skip_depth_ps", 0) != 0;
#endif
    g_cur_ps_slow = false;
    g_cur_ps_skip = false;
    for (uint32_t h : g_skip_handles) g_cur_ps_skip |= h == handle;  // usually empty
    if (!on) return;
    for (uint32_t h : g_slow_handles) g_cur_ps_slow |= h == handle;  // normally one entry; this runs on every shader change
}
std::string g_rt_skip;  // re-read from rt_skip.txt every 5 s: passes can be switched off in a running level
bool GpuProfileFull();
bool g_gpu_capturing = false;
uint32_t g_gpu_draws = 0;
bool RtStatsOn() { static const bool on = SettingInt("rt_stats", 0) != 0; return on; }
void RtTrack(uint32_t index, IDirect3DSurface9* s) {
    if (index != 0) return;
    D3DSURFACE_DESC d{};
    g_rt_desc = s && SUCCEEDED(s->GetDesc(&d)) ? d : D3DSURFACE_DESC{};
    g_rt_is_depth = g_rt_desc.Format == D3DFMT_R32F;
    IDirect3DCubeTexture9* cube = nullptr;
    g_rt_is_env = IsCubeFace(s, &cube);
    g_rt_env_skip = false;
    if (g_rt_is_env) {
        const int per = EnvFacesPerFrame();
        if (per < 6) {
            const uint32_t idx = g_env_binds[cube]++;  // the k-th face of this cube bound this frame
            g_rt_env_skip = int((idx + g_frames.load(std::memory_order_relaxed)) % 6) >= per;
        }
    }
    RtClassify();
    if (!RtStatsOn() && !GpuProfileFull()) return;
    char b[48] = "null";
    if (s && SUCCEEDED(s->GetDesc(&d))) snprintf(b, sizeof b, "%ux%u", d.Width, d.Height);
    g_rt_key = b;
    if (s) { snprintf(b, sizeof b, "/%u", unsigned(d.Format)); ++g_rt_stats[g_rt_key + b].sets; }
    if (s) g_rt_key += b;
}
// The shadow map passes bind their depth map (512x512, 1024x1024) with a 32x32 colour target that nothing reads. DXVK
// renders only the area every attachment covers, 32x32: the rest of the shadow map stayed cleared and lights and
// shadows came out as streaks. Such passes get a colour target of the NULL format (no memory, no attachment in
// DXVK) as large as the depth map instead.
IDirect3DSurface9* ShadowColorTarget(IDirect3DDevice9* dev, uint32_t index, IDirect3DSurface9* s) {
    static const bool on = SettingInt("shadow_null_rt", 1) != 0;
    if (!on || index != 0 || !s || !g_ds_desc.Width) return s;
    D3DSURFACE_DESC d{};
    if (FAILED(s->GetDesc(&d)) || d.Width != 32 || d.Height != 32) return s;
    if (g_ds_desc.Width <= 32 || g_ds_desc.Format == D3DFMT_D24S8) return s;  // cube faces, HDR: real depth+stencil
    static std::map<std::pair<UINT, UINT>, IDirect3DSurface9*> nulls;
    IDirect3DSurface9*& n = nulls[{g_ds_desc.Width, g_ds_desc.Height}];
    if (!n) {
        HRESULT r = dev->CreateRenderTarget(g_ds_desc.Width, g_ds_desc.Height, D3DFORMAT(MAKEFOURCC('N', 'U', 'L', 'L')),
                                            D3DMULTISAMPLE_NONE, 0, FALSE, &n, nullptr);
        Log("d3d9: NULL colour target %ux%u for shadow passes: %s", g_ds_desc.Width, g_ds_desc.Height, SUCCEEDED(r) ? "ok" : "failed");
        if (FAILED(r)) n = s;
    }
    return n;
}
// Lazy depth buffer (setting lazy_ds, off by default). The game keeps its depth buffer bound through many
// passes that never test or write depth (post-processing, HDR, bloom), and on a tiled GPU every pass with a depth
// attachment loads and stores it: DXVK reported 52 render passes a frame with the GPU busy all the time. The depth
// buffer the game sets is only handed to DXVK once a draw has depth or stencil enabled (or a Clear touches it), and
// stays bound until the game changes it. Before the game's first SetDepthStencilSurface (and after a Reset) calls
// pass straight through.
bool g_lazy_off_now = false;  // A/B switch while running: a file lazy_ds_off in the working directory (checked every 2 s)
bool LazyDsOn() {
    // Off by default: an A/B in one run on the Pixel 6 showed no fps difference (the passes cost is not the depth loads).
    static const bool on = SettingInt("lazy_ds", 0) != 0;
    return on && !g_lazy_off_now;
}
bool g_lazy_active = false;              // the game set a depth buffer since the device was created or reset
IDirect3DSurface9* g_lazy_game = nullptr;   // what the game has bound
IDirect3DSurface9* g_lazy_bound = nullptr;  // what DXVK has bound
bool g_z_enable = true, g_stencil_enable = false;
// Holds a reference on the game's depth buffer while it is not bound in DXVK (so it cannot go away unseen); dropped
// before a Reset, which fails while default-pool resources are referenced.
void LazyDsReset() {
    if (g_lazy_game) g_lazy_game->Release();
    g_lazy_active = false;
    g_lazy_game = g_lazy_bound = nullptr;
    g_z_enable = true;
    g_stencil_enable = false;
}
// SetDepthStencilSurface: true = handled here (nothing to pass on).
bool LazyDsSet(IDirect3DDevice9* dev, IDirect3DSurface9* s) {
    if (!LazyDsOn()) return false;
    if (!g_lazy_active) {
        g_lazy_active = true;
        IDirect3DSurface9* cur = nullptr;  // what DXVK has now (the automatic depth buffer)
        if (SUCCEEDED(dev->GetDepthStencilSurface(&cur)) && cur) { g_lazy_bound = cur; cur->Release(); }
    }
    if (s) s->AddRef();
    if (g_lazy_game) g_lazy_game->Release();
    g_lazy_game = s;
    if (g_lazy_bound && g_lazy_bound != s) {  // never leave another (maybe smaller) depth buffer bound
        dev->SetDepthStencilSurface(nullptr);
        g_lazy_bound = nullptr;
    }
    return true;
}
void LazyDsPoll(IDirect3DDevice9* dev) {
    static auto last = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(2)) return;
    last = now;
    bool off = access("lazy_ds_off", F_OK) == 0;
    if (off == g_lazy_off_now) return;
    static auto since = now;
    static uint64_t since_frame = 0;
    uint64_t frame = g_frames.load(std::memory_order_relaxed);
    Log("lazy_ds: %s -> %s; the last %.0f s ran at %.1f fps", g_lazy_off_now ? "off" : "on", off ? "off" : "on",
        std::chrono::duration<double>(now - since).count(),
        double(frame - since_frame) / std::chrono::duration<double>(now - since).count());
    since = now;
    since_frame = frame;
    if (off && g_lazy_active) {  // hand the game's depth buffer back and pass calls through again
        dev->SetDepthStencilSurface(g_lazy_game);
        if (g_lazy_game) g_lazy_game->Release();
        g_lazy_active = false;
        g_lazy_game = g_lazy_bound = nullptr;
    }
    g_lazy_off_now = off;
}
void AbPoll(uint64_t frame) {
    g_ab_frame = frame;
    static auto last = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(2)) return;
    last = now;
    static const char* const kNames[] = {"none", "aniso", "prepass", "post", "shadows", "env", "occwait", "prepasssmall"};
    int mode = kAbNone;
    if (FILE* f = fopen("ab_off", "r")) {
        char b[32] = "";
        if (fgets(b, sizeof b, f)) {
            b[strcspn(b, "\r\n ")] = 0;
            for (int i = 1; i < 8; ++i) if (strcmp(b, kNames[i]) == 0) mode = i;
        }
        fclose(f);
    }
    if (mode == g_ab) return;
    static auto since = now;
    static uint64_t since_frame = frame;
    double secs = std::chrono::duration<double>(now - since).count();
    Log("ab: %s for %.0f s: %.1f fps (occlusion not ready %u times)", kNames[g_ab], secs, secs > 0 ? double(frame - since_frame) / secs : 0.0,
        g_occ_pending.exchange(0));
    since = now;
    since_frame = frame;
    g_ab = mode;
}
void LazyDsNeed(IDirect3DDevice9* dev) {
    if (!g_lazy_active || g_lazy_bound == g_lazy_game) return;
    dev->SetDepthStencilSurface(g_lazy_game);
    g_lazy_bound = g_lazy_game;
}
void LazyDsDraw(IDirect3DDevice9* dev) {
    if (g_lazy_active && g_lazy_bound != g_lazy_game && (g_z_enable || g_stencil_enable)) LazyDsNeed(dev);
}
void LazyDsState(uint32_t state, uint32_t value) {
    if (state == D3DRS_ZENABLE) g_z_enable = value != 0;
    else if (state == D3DRS_STENCILENABLE) g_stencil_enable = value != 0;
}
HRESULT LazyDsGet(IDirect3DDevice9* dev, IDirect3DSurface9** out) {
    if (!g_lazy_active || !out) return dev->GetDepthStencilSurface(out);
    *out = g_lazy_game;
    if (!g_lazy_game) return D3DERR_NOTFOUND;
    g_lazy_game->AddRef();
    return D3D_OK;
}
// Shadow maps refreshed every other frame. Outdoors (Sicily, the city by day) the sun's shadow maps take ~14 ms of a
// ~40 ms GPU frame on the Pixel 6: 8 passes of 130-420 draws. Setting shadow_far_every (default 1 =
// off): shadow passes after the first shadow_near_maps (default 1, the nearest cascade comes first) are drawn only
// every N-th frame, staggered; skipped ones keep last frame's map (draws and clears dropped). A depth map the game binds
// more than once in a frame (shared between lights) is never skipped: its content would belong to another light.
uint32_t g_shadow_seq = 0;                             // shadow passes bound this frame (render thread only)
bool g_ds_shadow_skip = false;                         // the bound shadow map is not redrawn this frame
std::unordered_map<void*, uint32_t> g_shadow_binds;    // depth map -> binds this frame
std::unordered_set<void*> g_shadow_shared;             // depth maps bound twice in one frame: never skipped
std::string g_shadow_order;                            // the frame's shadow passes, logged every 600 frames
// Off (1) unless shadow_cache = 0: with the game's own shadow map cache on (m2_imports.cpp Hook_RendererSetup) a far
// map is drawn only when it changed, and dropping that draw would leave it stale until the next change.
int ShadowFarEvery() {
    static const int n = SettingInt("shadow_cache", 1) != 0 ? 1 : SettingInt("shadow_far_every", 1);
    return n < 1 ? 1 : n;
}
void DsTrack(IDirect3DSurface9* s) {
    D3DSURFACE_DESC d{};
    g_ds_is_big = s && SUCCEEDED(s->GetDesc(&d)) && d.Width > 32;
    g_ds_desc = s ? d : D3DSURFACE_DESC{};
    g_ds_shadow_skip = false;
    if (s && d.Format == D3DFMT_D16 && d.Width >= 512) {
        const uint32_t seq = g_shadow_seq++;
        if (++g_shadow_binds[s] > 1) g_shadow_shared.insert(s);
        static const int near_maps = SettingInt("shadow_near_maps", 1);
        const int every = ShadowFarEvery();
        const uint64_t frame = g_frames.load(std::memory_order_relaxed);
        g_ds_shadow_skip = every > 1 && int(seq) >= near_maps && !g_shadow_shared.count(s) &&
                           (frame + seq) % uint64_t(every) != 0;
        if (frame % 600 == 0) {
            char b[64];
            snprintf(b, sizeof b, " %u:%p:%u%s", seq, (void*)s, d.Width, g_ds_shadow_skip ? "(skip)" : "");
            g_shadow_order += b;
        }
    }
    RtClassify();
}
void EnvFrameReset() {
    g_env_binds.clear();
    if (!g_shadow_order.empty()) {
        Log("d3d9: shadow passes this frame:%s; shared maps %zu", g_shadow_order.c_str(), g_shadow_shared.size());
        g_shadow_order.clear();
    }
    g_shadow_seq = 0;
    g_shadow_binds.clear();
}
void GpuDrillDraw(uint32_t prims);
bool RtSkip(uint32_t prims) {
    if (g_rt_is_depth && g_cur_ps_slow) return true;
    if (g_cur_ps_skip) return true;
    if (g_rt_env_skip) { g_env_skipped.fetch_add(1, std::memory_order_relaxed); return true; }  // a cube face that is not this frame's (env_faces_per_frame)
    if (g_rt_is_shadow && g_ds_shadow_skip) { g_shadow_skipped.fetch_add(1, std::memory_order_relaxed); return true; }  // shadow_far_every
    if (g_gpu_capturing) { GpuDrillDraw(prims); ++g_gpu_draws; }
    if (g_rt_is_occlusion && SkipOcclusionPass()) return true;
    switch (g_ab) {
        case kAbPrepass: if (g_rt_is_depth) return true; break;
        case kAbPost: if (g_rt_is_small) return true; break;
        case kAbShadows: if (g_rt_is_shadow) return true; break;
        default: break;
    }
    // Small draws of the R32F depth pre-pass (setting prepass_min_prims, default 0 = off; A/B variant prepasssmall
    // uses 64): on Mali each draw costs ~4-5 us there whatever its size, and small objects matter little to what
    // the pass feeds (soft particles, SSAO-like effects). Experiment only.
    if (g_rt_is_depth) {
        static const uint32_t min_prims = uint32_t(SettingInt("prepass_min_prims", 0));
        const uint32_t lim = g_ab == kAbPrepassSmall ? 64u : min_prims;
        if (prims < lim) return true;
    }
    if (!RtStatsOn()) return false;
    RtStat& st = g_rt_stats[g_rt_key];
    ++st.draws;
    st.prims += prims;
    ++g_ps_stats[g_cur_ps].draws; g_ps_stats[g_cur_ps].prims += prims;
    ++g_vs_stats[g_cur_vs].draws; g_vs_stats[g_cur_vs].prims += prims;
    if (g_skip_ps.count(g_cur_ps)) return true;
    return g_rt_skip == "all" || (!g_rt_skip.empty() && g_rt_key.rfind(g_rt_skip, 0) == 0);
}
// Clear: dropped together with the draws of a skipped cube face (a cleared face would go black until its turn).
bool ClearSkip() { return g_rt_env_skip || (g_rt_is_shadow && g_ds_shadow_skip); }
void RtLog() {
    if (!RtStatsOn()) return;
    static auto last = std::chrono::steady_clock::now();
    static uint64_t frames = 0;
    ++frames;
    auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(5)) return;
    last = now;
    g_rt_skip.clear();
    g_skip_ps.clear();
    if (FILE* f = fopen("rt_skip.txt", "r")) {
        char b[64] = "";
        if (fgets(b, sizeof b, f)) { b[strcspn(b, "\r\n ")] = 0; g_rt_skip = b; }
        // further lines: pixel shader handles (hex) whose draws are dropped in every pass, for bisecting a slow scene
        g_skip_ps.clear();
        unsigned h;
        while (fscanf(f, "%x", &h) == 1) g_skip_ps.insert(h);
        fclose(f);
    }
    Log("rt: skip '%s' +%zu shaders, %.1f fps", g_rt_skip.c_str(), g_skip_ps.size(), double(frames) / 5.0);
    for (auto& [k, v] : g_rt_stats)
        if (v.draws || v.sets) Log("rt %s: %llu draws %llu prims %llu sets / %llu frames", k.c_str(), (unsigned long long)v.draws, (unsigned long long)v.prims, (unsigned long long)v.sets, (unsigned long long)frames);
    for (auto* m : {&g_ps_stats, &g_vs_stats}) {
        for (auto& [k, v] : *m)
            if (v.draws * 50 >= 1) Log("sh %s%08x hash %08x: %llu draws %llu prims", m == &g_ps_stats ? "ps" : "vs", k, g_shader_hash.count(k) ? g_shader_hash[k] : 0, (unsigned long long)v.draws, (unsigned long long)v.prims);
        m->clear();
    }
    g_rt_stats.clear();
    frames = 0;
}

// GPU profiler (setting gpu_profile = 1): every 5 s one frame gets a GPU timestamp at each render target change and at
// its end; a few frames later the results give the GPU time of each pass, logged as "gpu:" lines with the pass's
// target, format and draw count. Per pass, not per draw: on a tiler a timestamp inside a pass means little.
struct GpuStamp { IDirect3DQuery9* q; std::string label; uint32_t draws; };
std::vector<GpuStamp> g_gpu_stamps;
IDirect3DQuery9* g_gpu_freq = nullptr;
uint64_t g_gpu_frame = 0, g_gpu_collect_at = 0;
std::string g_gpu_label = "frame start";
// gpu_profile = 2 (Android default) logs only the frame's total, every 10 s: with the perf lines it tells reports whether
// the GPU is what limits the frame rate.
int GpuProfileMode() {
#ifdef __ANDROID__
    static const int mode = SettingInt("gpu_profile", 2);
#else
    static const int mode = SettingInt("gpu_profile", 0);
#endif
    return mode;
}
bool GpuProfileFull() { return GpuProfileMode() == 1; }
bool GpuProfileOn() { return GpuProfileMode() != 0; }
// Drill-down: once a pass took over 200 ms, later captures put a timestamp before every draw of passes with that
// target (up to 4096 a frame) and log the slowest draws with their shaders: the way to find a shader that stalls the
// GPU for seconds (then dropped with skip_ps = <hash>).
std::string g_gpu_drill;
IDirect3DDevice9* g_gpu_dev = nullptr;
uint32_t g_drill_stamps = 0;
void GpuStampNow(IDirect3DDevice9* dev, const std::string& next_label);
void GpuDrillDraw(uint32_t prims) {
    if (g_gpu_drill.empty() || g_rt_key != g_gpu_drill || !g_gpu_dev || g_drill_stamps >= 4096) return;
    ++g_drill_stamps;
    char b[96];
    snprintf(b, sizeof b, "draw ps %08x vs %08x, %u prims", g_shader_hash.count(g_cur_ps) ? g_shader_hash[g_cur_ps] : 0,
             g_shader_hash.count(g_cur_vs) ? g_shader_hash[g_cur_vs] : 0, prims);
    GpuStampNow(g_gpu_dev, b);
}
void GpuStampNow(IDirect3DDevice9* dev, const std::string& next_label) {
    IDirect3DQuery9* q = nullptr;
    if (SUCCEEDED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &q)) && q) {
        q->Issue(D3DISSUE_END);
        g_gpu_stamps.push_back({q, g_gpu_label, g_gpu_draws});
    }
    g_gpu_label = next_label;
    g_gpu_draws = 0;
}
void GpuMark(IDirect3DDevice9* dev, uint32_t index) {
    if (!g_gpu_capturing || index != 0 || !GpuProfileFull()) return;
    GpuStampNow(dev, g_rt_key);
}
// Called from Present: starts a capture now and then, closes the frame being captured, collects finished ones.
void GpuFrame(IDirect3DDevice9* dev, uint64_t frame) {
    static bool failed = false;  // the report sample met a driver without usable timestamps: not tried again
    if (!GpuProfileOn() || failed) return;
    static auto last = std::chrono::steady_clock::now();
    if (g_gpu_capturing) {
        GpuStampNow(dev, "after present");
        g_gpu_capturing = false;
        g_gpu_collect_at = frame + 3;
    } else if (g_gpu_collect_at && frame >= g_gpu_collect_at) {
        // The report sample does not wait for a GPU that is behind (the full profile below does, up to 200 ms).
        if (!GpuProfileFull()) {
            const bool ready = g_gpu_stamps.size() > 1 && g_gpu_stamps.back().q->GetData(nullptr, 0, D3DGETDATA_FLUSH) == S_OK;
            if (!ready && g_gpu_stamps.size() > 1 && frame < g_gpu_collect_at + 60) return;
            failed = !ready;
        }
        std::vector<uint64_t> t(g_gpu_stamps.size(), 0);
        uint64_t freq = 0;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(failed ? 0 : 200);
        bool ok = !failed;
        while (g_gpu_freq->GetData(&freq, sizeof freq, D3DGETDATA_FLUSH) == S_FALSE && std::chrono::steady_clock::now() < deadline) {}
        for (size_t k = 0; ok && k < g_gpu_stamps.size(); ++k)
            while (true) {
                HRESULT r = g_gpu_stamps[k].q->GetData(&t[k], sizeof t[k], D3DGETDATA_FLUSH);
                if (r == S_OK) break;
                if (r != S_FALSE || std::chrono::steady_clock::now() > deadline) { ok = false; break; }
            }
        if (ok && freq && g_gpu_stamps.size() > 1) {
            std::vector<std::pair<double, size_t>> pass;
            for (size_t k = 1; k < g_gpu_stamps.size(); ++k)
                pass.push_back({double(t[k] - t[k - 1]) * 1000.0 / double(freq), k});
            double total = double(t.back() - t.front()) * 1000.0 / double(freq);
            std::sort(pass.rbegin(), pass.rend());
            Log("gpu: frame %llu, %.1f ms on the GPU, %zu passes", (unsigned long long)g_gpu_frame, total, pass.size());
            if (!GpuProfileFull()) pass.clear();
            size_t shown = 0;
            for (size_t k = 0; k < pass.size() && shown < 12; ++k) {
                const GpuStamp& st = g_gpu_stamps[pass[k].second];
                if (!g_gpu_drill.empty() && st.label.rfind("draw ", 0) == 0) continue;  // draws are listed below
                Log("gpu:   %6.2f ms  %s, %u draws", pass[k].first, st.label.c_str(), st.draws);
                ++shown;
            }
            if (!g_gpu_drill.empty()) {
                shown = 0;
                for (size_t k = 0; k < pass.size() && shown < 15; ++k) {
                    const GpuStamp& st = g_gpu_stamps[pass[k].second];
                    if (st.label.rfind("draw ", 0) != 0) continue;
                    Log("gpu: drill %s: %8.2f ms  %s", g_gpu_drill.c_str(), pass[k].first, st.label.c_str());
                    ++shown;
                }
            }
            // start or stop drilling
            if (g_gpu_drill.empty() && !pass.empty() && pass[0].first > 200.0) {
                g_gpu_drill = g_gpu_stamps[pass[0].second].label;
                Log("gpu: %s took %.0f ms: timing each of its draws from the next capture", g_gpu_drill.c_str(), pass[0].first);
            } else if (!g_gpu_drill.empty() && total < 100.0) {
                Log("gpu: frames are fast again, drill-down of %s stopped", g_gpu_drill.c_str());
                g_gpu_drill.clear();
            }
        } else {
            Log("gpu: frame %llu: timestamps not available", (unsigned long long)g_gpu_frame);
        }
        for (auto& st : g_gpu_stamps) st.q->Release();
        g_gpu_stamps.clear();
        g_gpu_collect_at = 0;
    } else if (!g_gpu_collect_at && std::chrono::steady_clock::now() - last > std::chrono::seconds(GpuProfileFull() ? 5 : 10)) {
        last = std::chrono::steady_clock::now();
        if (!g_gpu_freq && FAILED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &g_gpu_freq))) return;
        g_gpu_freq->Issue(D3DISSUE_END);
        g_gpu_capturing = true;
        g_gpu_dev = dev;
        g_drill_stamps = 0;
        g_gpu_frame = frame;
        g_gpu_label = "frame start (" + g_rt_key + ")";
        g_gpu_draws = 0;
        GpuStampNow(dev, g_rt_key);
    }
}

#include "d3d9_gen.inc"

namespace {

// Debug (setting api_stats = 1): calls per IDirect3DDevice9 method, logged every 5 s with the per-frame rate, to
// find what the GPU's many near-empty render passes are (clears, StretchRect, GetRenderTargetData...).
constexpr size_t kApiSlots = 160;
ImportFn g_api_fn[kApiSlots];
const char* g_api_name[kApiSlots];
uint32_t g_api_calls[kApiSlots];  // plain: the game renders from one thread; a lost count only blurs a debug stat
bool g_api_trace;  // this frame's render target / depth / clear sequence is being written down (api_stats = 2)
void ApiTrace(size_t k, Ctx* c);
template <size_t N> void ApiCounted(Ctx* c) {
    ++g_api_calls[N];
    if (g_api_trace) ApiTrace(N, c);
    g_api_fn[N](c);
}
template <size_t... N> constexpr std::array<ImportFn, sizeof...(N)> ApiTable(std::index_sequence<N...>) {
    return {&ApiCounted<N>...};
}
constexpr std::array<ImportFn, kApiSlots> g_api_counted = ApiTable(std::make_index_sequence<kApiSlots>());

std::string g_trace;
unsigned g_trace_draws;
std::string SurfaceName(uint32_t guest) {
    if (!guest) return "null";
    char b[64];
    D3DSURFACE_DESC d{};
    if (auto* s = Unwrap<IDirect3DSurface9>(guest)) s->GetDesc(&d);
    snprintf(b, sizeof b, "%x:%ux%u/%u", guest & 0xffffff, d.Width, d.Height, unsigned(d.Format));
    return b;
}
void ApiTrace(size_t k, Ctx* c) {
    std::string n = g_api_name[k];
    if (n.rfind("Draw", 0) == 0) { ++g_trace_draws; return; }
    char b[160];
    if (n == "SetRenderTarget") snprintf(b, sizeof b, "RT%u=%s%s", Arg(c, 1), SurfaceName(Arg(c, 2)).c_str(), IsCubeFace(Unwrap<IDirect3DSurface9>(Arg(c, 2))) ? "(cube)" : "");
    else if (n == "SetDepthStencilSurface") snprintf(b, sizeof b, "DS=%s", SurfaceName(Arg(c, 1)).c_str());
    else if (n == "Clear") snprintf(b, sizeof b, "Clear(%u rects, flags %x)", Arg(c, 1), Arg(c, 3));
    else if (n == "StretchRect") snprintf(b, sizeof b, "StretchRect(%s -> %s)", SurfaceName(Arg(c, 1)).c_str(), SurfaceName(Arg(c, 3)).c_str());
    else if (n == "SetRenderState") {
        // depth test/write and colour writes: what the depth pre-pass and the passes after it rely on
        static uint32_t last[256];
        uint32_t st = Arg(c, 1), v = Arg(c, 2);
        if (st >= 256 || (st != D3DRS_ZENABLE && st != D3DRS_ZWRITEENABLE && st != D3DRS_ZFUNC && st != D3DRS_COLORWRITEENABLE) || last[st] == v) return;
        last[st] = v;
        snprintf(b, sizeof b, "%s=%u", st == D3DRS_ZENABLE ? "zen" : st == D3DRS_ZWRITEENABLE ? "zw" : st == D3DRS_ZFUNC ? "zf" : "cw", v);
    }
    else if (n == "SetTexture") {
        // a render target read back as a texture (sampler, surface of level 0) only: shows which pass consumes which
        uint32_t t = Arg(c, 2);
        if (!t) return;
        auto* bt = Unwrap<IDirect3DBaseTexture9>(t);
        IDirect3DTexture9* tex = nullptr;
        if (!bt || FAILED(bt->QueryInterface(__uuidof(IDirect3DTexture9), reinterpret_cast<void**>(&tex))) || !tex) return;
        D3DSURFACE_DESC d{};
        tex->GetLevelDesc(0, &d);
        tex->Release();
        if (!(d.Usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL))) return;
        snprintf(b, sizeof b, "tex%u=%x:%ux%u/%u", Arg(c, 1), t & 0xffffff, d.Width, d.Height, unsigned(d.Format));
    }
    else if (n == "Present" || n == "SetViewport" || n == "GetRenderTargetData" || n == "UpdateSurface" || n == "ColorFill" || n == "UpdateTexture") snprintf(b, sizeof b, "%s", n.c_str());
    else return;
    if (g_trace_draws) { g_trace += " [" + std::to_string(g_trace_draws) + " draws]"; g_trace_draws = 0; }
    g_trace += " ";
    g_trace += b;
}

}  // namespace

void ApiLog(uint64_t frame) {
    static const int mode = SettingInt("api_stats", 0);
    static const bool on = mode != 0;
    if (g_api_trace) {  // one frame recorded: write it out in pieces (logcat cuts long lines)
        g_api_trace = false;
        Log("api trace frame %llu:", (unsigned long long)frame);
        for (size_t i = 0; i < g_trace.size(); i += 900) Log("api trace: %s", g_trace.substr(i, 900).c_str());
        g_trace.clear();
    }
    static uint64_t last_frame = 0;
    static auto last = std::chrono::steady_clock::now();
    if (!on) return;
    auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(5) || frame == last_frame) return;
    double frames = double(frame - last_frame);
    last = now; last_frame = frame;
    std::vector<std::pair<uint32_t, size_t>> v;
    for (size_t k = 0; k < kApiSlots; ++k)
        if (g_api_calls[k]) v.push_back({g_api_calls[k], k});
    std::sort(v.rbegin(), v.rend());
    std::string line;
    for (auto& [n, k] : v) {
        char b[96];
        snprintf(b, sizeof b, " %s %.1f", g_api_name[k], n / frames);
        line += b;
        g_api_calls[k] = 0;
    }
    Log("api per frame:%s", line.c_str());
    if (mode == 2) { g_api_trace = true; g_trace_draws = 0; }
}

void ProfileThisThread();  // profiler.cpp, cpu_profile = 3
namespace {

#include "d3d9_queue.inc"

// Builds the guest vtables (one thunk per method) and registers Direct3DCreate9.
struct Registrar {
    Registrar() {
        static const ImportDef create[] = {{"d3d9.dll", "Direct3DCreate9", x_Direct3DCreate9}};
        RegisterImports(create, 1);
        for (const InterfaceDef& i : kInterfaces) {
            std::vector<ImportDef> defs;
            const bool count = std::string(i.name) == "IDirect3DDevice9";  // always: settings are not read yet
            for (size_t k = 0; k < i.count; ++k) {
                std::string n = std::string(i.name) + "::" + i.methods[k].name;
                ImportFn fn = i.methods[k].fn;
                if (count && k < kApiSlots) { g_api_fn[k] = fn; g_api_name[k] = i.methods[k].name; fn = g_api_counted[k]; }
                const char* full = strdup(n.c_str());
                defs.push_back({"d3d9.com", full, QWrap(full, fn)});
            }
            RegisterImports(defs.data(), defs.size());
        }
    }
} g_registrar;

}  // namespace

// Called once guest memory exists (the vtables live there).
void InitD3D9Bridge() {
    QStart();
    FxStart();
    for (const InterfaceDef& i : kInterfaces) {
        uint32_t vt = HeapAlloc(uint32_t(4 * i.count));
        for (size_t k = 0; k < i.count; ++k) {
            std::string n = std::string(i.name) + "::" + i.methods[k].name;
            W32(vt + uint32_t(4 * k), ImportThunk("d3d9.com", n.c_str()));
        }
        g_vtables[i.name] = vt;
    }
}

}  // namespace native

namespace native {
// Debug console `tex ADDR`: level 0 of a texture the game created (size, format, how much of it is non-zero).
std::string DebugTexture(uint32_t guest) {
    std::lock_guard<std::recursive_mutex> lock(g_mutex);
    uint32_t index = R32(guest + 4);
    if (!guest || !g_hosts.Valid(index)) return "not a D3D object\n";
    auto* base = static_cast<IDirect3DBaseTexture9*>(g_hosts.Get(index));
    IDirect3DTexture9* tex = nullptr;
    if (FAILED(base->QueryInterface(__uuidof(IDirect3DTexture9), reinterpret_cast<void**>(&tex))) || !tex) return "not a 2D texture\n";
    tex->Release();
    D3DSURFACE_DESC d;
    tex->GetLevelDesc(0, &d);
    D3DLOCKED_RECT lr;
    char b[256];
    if (FAILED(tex->LockRect(0, &lr, nullptr, D3DLOCK_READONLY))) {
        snprintf(b, sizeof b, "%ux%u fmt %x pool %d: LockRect failed\n", d.Width, d.Height, int(d.Format), int(d.Pool));
        return b;
    }
    uint32_t rows = d.Height;
    bool dxt = d.Format == D3DFMT_DXT1 || d.Format == D3DFMT_DXT3 || d.Format == D3DFMT_DXT5;
    if (dxt) rows = (d.Height + 3) / 4;
    size_t n = size_t(lr.Pitch) * rows, nz = 0;
    uint64_t sum = 0;
    for (size_t i = 0; i < n; ++i) {
        uint8_t v = static_cast<uint8_t*>(lr.pBits)[i];
        nz += v != 0;
        sum += v;
    }
    tex->UnlockRect(0);
    snprintf(b, sizeof b, "%ux%u fmt %x pool %d usage %x levels %u pitch %d: %zu of %zu bytes non-zero, mean %.1f\n", d.Width, d.Height,
             int(d.Format), int(d.Pool), d.Usage, tex->GetLevelCount(), int(lr.Pitch), nz, n, n ? double(sum) / double(n) : 0.0);
    return b;
}
}  // namespace native

#include "d3dx_queue.inc"

// D3DXCreateTextureFromFileInMemoryEx (d3dx9_35, wrapped in the Makefile): a DXT file that brings its whole mip chain
// and is taken as it is (every size, format and level argument left to D3DX) only needs its blocks copied.
namespace {
using namespace native;
bool CopiesDxtBlocks(const uint8_t* file, uint32_t size) {
    uint32_t h[32];
    if (size < sizeof h) return false;
    memcpy(h, file, sizeof h);
    if (h[0] != MAKEFOURCC('D', 'D', 'S', ' ') || h[28]) return false;  // caps2: cube or volume
    const uint32_t height = h[3], width = h[4], mips = h[7], fourcc = h[21];
    if (fourcc != MAKEFOURCC('D', 'X', 'T', '1') && fourcc != MAKEFOURCC('D', 'X', 'T', '3') &&
        fourcc != MAKEFOURCC('D', 'X', 'T', '5'))
        return false;
    if (width < 4 || height < 4 || (width & (width - 1)) || (height & (height - 1))) return false;  // D3DX resizes those
    uint32_t full = 1;
    for (uint32_t s = width > height ? width : height; s > 1; s >>= 1) ++full;
    return mips >= full;  // missing levels are filtered from the decoded ones, as before
}
// A DXT5 file with its top level only -> the same file with every level as D3DX would filter them, on the guest heap
// (0 = not such a file). `cw`: the x87 control word D3DX would run with.
uint32_t WithMips(uint32_t data, uint32_t size, uint32_t* new_size, uint16_t cw) {
    uint32_t h[32];
    if (size < sizeof h || (!g_decode_dxt && !(cw >> 8 & 3))) return 0;  // single precision rounds differently: D3DX does those
    memcpy(h, Ptr<uint8_t>(data), sizeof h);
    const uint32_t height = h[3], width = h[4];
    if (h[0] != MAKEFOURCC('D', 'D', 'S', ' ') || h[28] || h[21] != MAKEFOURCC('D', 'X', 'T', '5') || h[7] > 1) return 0;
    if (width < 4 || height < 4 || width > 4096 || height > 4096 || (width & (width - 1)) || (height & (height - 1))) return 0;
    if (size - sizeof h < width * height) return 0;
    std::vector<uint8_t> tail;
    if (g_decode_dxt) {  // no BC on this GPU: the quicker approximate builder
        dxt_mips_fast::Build(Ptr<uint8_t>(data) + sizeof h, width, height, tail);
    } else {
        float weight[3], winv[3];  // d3dx9_35's perceptual colour weights and their inverses
        memcpy(weight, Ptr<uint8_t>(0x1036ae44), sizeof weight);
        memcpy(winv, Ptr<uint8_t>(0x1036ae54), sizeof winv);
        if (!dxt_mips::Build(Ptr<uint8_t>(data) + sizeof h, width, height, weight, winv, tail)) return 0;
    }
    uint32_t levels = 1;
    for (uint32_t s = width > height ? width : height; s > 1; s >>= 1) ++levels;
    h[2] |= 0x20000;    // DDSD_MIPMAPCOUNT
    h[7] = levels;
    h[27] |= 0x400008;  // DDSCAPS_MIPMAP | DDSCAPS_COMPLEX
    *new_size = uint32_t(sizeof h + width * height + tail.size());
    const uint32_t out = HeapAlloc(*new_size);
    if (!out) return 0;
    memcpy(Ptr<uint8_t>(out), h, sizeof h);
    memcpy(Ptr<uint8_t>(out) + sizeof h, Ptr<uint8_t>(data) + sizeof h, width * height);
    memcpy(Ptr<uint8_t>(out) + sizeof h + width * height, tail.data(), tail.size());
    return out;
}
// D3DX does not copy a level under 4 pixels from a DDS but packs it once more: those get the file's blocks.
void PutSmallLevels(IDirect3DTexture9* t, const uint8_t* dds) {
    uint32_t h[32];
    memcpy(h, dds, sizeof h);
    const TexAdapt* a = AdaptOf(t);
    if (a && a->decode) return;
    const uint8_t* blocks = dds + sizeof h;
    for (uint32_t level = 0, w = h[4], hg = h[3]; level < h[7]; ++level) {
        const uint32_t row = (w + 3) / 4 * 16, rows = (hg + 3) / 4;
        D3DLOCKED_RECT lr;
        if ((w < 4 || hg < 4) && SUCCEEDED(t->LockRect(level - (a ? a->skip : 0), &lr, nullptr, 0))) {
            for (uint32_t r = 0; r < rows; ++r) memcpy(static_cast<uint8_t*>(lr.pBits) + r * lr.Pitch, blocks + r * row, row);
            t->UnlockRect(level - (a ? a->skip : 0));
        }
        blocks += row * rows;
        w = w > 1 ? w / 2 : 1, hg = hg > 1 ? hg / 2 : 1;
    }
}
// A texture that loses `skip` levels must get the file's own smaller levels: handed the whole file, D3DX would find a
// level 0 surface of half its size and decode, shrink and pack every level again (other texels than the PC's, and most
// of a phone's loading time). So D3DX gets the file without its top levels. Only for a DDS with the whole chain that
// D3DX takes level by level (DXT, 24 and 32 bit RGB). Returns the new file on the guest heap, or 0.
uint32_t DropTopLevels(uint32_t data, uint32_t size, uint32_t* new_size, UINT* skip) {
    uint32_t h[32];
    if (size < sizeof h) return 0;
    memcpy(h, Ptr<uint8_t>(data), sizeof h);
    const uint32_t height = h[3], width = h[4], mips = h[7], fourcc = h[21], bits = h[22];
    if (h[0] != MAKEFOURCC('D', 'D', 'S', ' ') || h[28]) return 0;  // caps2: cube or volume
    if (!width || !height || width > 4096 || height > 4096 || (width & (width - 1)) || (height & (height - 1))) return 0;
    const uint32_t block = fourcc == MAKEFOURCC('D', 'X', 'T', '1') ? 8
                           : fourcc == MAKEFOURCC('D', 'X', 'T', '3') || fourcc == MAKEFOURCC('D', 'X', 'T', '5') ? 16 : 0;
    const bool rgb = !block && (h[20] & 0x44) == 0x40 && (bits == 24 || bits == 32) && h[23] == 0xff0000 &&
                     h[24] == 0xff00 && h[25] == 0xff;
    if (!block && !rgb) return 0;
    uint32_t full = 1;
    for (uint32_t s = width > height ? width : height; s > 1; s >>= 1) ++full;
    if (mips != full) return 0;
    const UINT n = SkipFor(width, height, 0);
    if (!n) return 0;
    auto bytes = [&](uint32_t level) {
        const uint32_t w = width >> level ? width >> level : 1, hg = height >> level ? height >> level : 1;
        return block ? (w + 3) / 4 * ((hg + 3) / 4) * block : w * hg * bits / 8;
    };
    uint32_t gone = 0, kept = 0;
    for (uint32_t l = 0; l < mips; ++l) (l < n ? gone : kept) += bytes(l);
    if (size - sizeof h < gone + kept) return 0;
    h[3] = height >> n ? height >> n : 1;
    h[4] = width >> n ? width >> n : 1;
    h[7] = mips - n;
    if (h[2] & 0x80000) h[5] = bytes(n);                   // DDSD_LINEARSIZE
    else if (h[2] & 0x8) h[5] = h[4] * (rgb ? bits / 8 : 1);  // DDSD_PITCH
    *new_size = uint32_t(sizeof h) + kept;
    const uint32_t out = HeapAlloc(*new_size);
    if (!out) return 0;
    memcpy(Ptr<uint8_t>(out), h, sizeof h);
    memcpy(Ptr<uint8_t>(out) + sizeof h, Ptr<uint8_t>(data) + sizeof h + gone, kept);
    *skip = n;
    return out;
}
// The texture D3DX made of such a file, shown to the engine at the full file's size again.
void RestoreSize(IDirect3DTexture9* t, UINT width, UINT height, UINT skip) {
    D3DSURFACE_DESC d;
    if (FAILED(t->GetLevelDesc(0, &d))) return;
    std::lock_guard<std::recursive_mutex> lock(g_mutex);
    auto it = g_adapt.emplace(t, TexAdapt{d.Format, 0, 0, 0, false, D3DFMT_A8R8G8B8}).first;
    it->second.width = width;
    it->second.height = height;
    it->second.skip = skip;
}
// WITCHERRE_MATH_CHECK: D3DX loads the file as it is too and every byte of the two textures is compared (`b` lacks
// the `skip` top levels of `a`).
void CompareTextures(IDirect3DTexture9* a, IDirect3DTexture9* b, UINT skip) {
    static unsigned textures = 0, levels = 0, differ = 0;
    const DWORD n = a->GetLevelCount();
    bool same = n == b->GetLevelCount() + skip;
    for (DWORD i = skip; same && i < n; ++i, ++levels) {
        D3DSURFACE_DESC d;
        D3DLOCKED_RECT x, y;
        if (FAILED(a->GetLevelDesc(i, &d)) || FAILED(a->LockRect(i, &x, nullptr, D3DLOCK_READONLY))) return;
        if (FAILED(b->LockRect(i - skip, &y, nullptr, D3DLOCK_READONLY))) return void(a->UnlockRect(i));
        const bool dxt = IsDxt(d.Format);
        const UINT rows = dxt ? (d.Height + 3) / 4 : d.Height;
        const UINT bytes = dxt ? (d.Width + 3) / 4 * BlockBytes(d.Format) : d.Width * BlockBytes(d.Format);
        for (UINT r = 0; same && r < rows; ++r)
            same = !memcmp(static_cast<uint8_t*>(x.pBits) + r * x.Pitch, static_cast<uint8_t*>(y.pBits) + r * y.Pitch, bytes);
        if (!same) Log("mips check: level %u of %ux%u differs", unsigned(i), unsigned(d.Width), unsigned(d.Height));
        a->UnlockRect(i), b->UnlockRect(i - skip);
    }
    ++textures;
    differ += !same;
    Log("mips check: %u textures, %u levels, %u differ", textures, levels, differ);
}
// May this file (one that passed CopiesDxtBlocks) be held as ASTC? DXT1 always, DXT5 while its alpha stays close.
bool FitsAstc(const uint8_t* file, uint32_t size) {
    uint32_t h[32];
    memcpy(h, file, sizeof h);
    if (h[21] == MAKEFOURCC('D', 'X', 'T', '1')) return true;
    const uint64_t bytes = uint64_t(h[3]) * h[4];  // a byte a pixel
    return h[21] == MAKEFOURCC('D', 'X', 'T', '5') && bytes + 128 <= size &&
           dxt_astc::AlphaError(file + 128, uint32_t(bytes / 16)) <= 4;  // mean square: 2 steps of 255
}
}  // namespace

extern "C" void __real_f_101f1875(Ctx* c);
extern "C" void __wrap_f_101f1875(Ctx* c) {
    // (device, data, size, width, height, levels, usage, format, pool, filter, mipfilter, key, info, palette, out)
    bool defaults = true;
    for (int i : {3, 4, 5}) defaults &= R32(c->esp + 4 + 4 * i) == 0xffffffffu;  // D3DX_DEFAULT
    const uint32_t format = R32(c->esp + 4 + 4 * 7);
    const bool outer = t_dxt_surfaces;
    const uint32_t args = c->esp + 4, data = R32(args + 4), size = R32(args + 8);
    uint32_t full = 0, full_size = 0;
    // every size and the mip filter DEFAULT, managed pool, no colour key
    const bool plain = defaults && format == 0xfffffffdu && R32(args + 40) == 0xffffffffu &&
                       R32(args + 32) == D3DPOOL_MANAGED && !R32(args + 44);
    if (plain || (g_decode_dxt && defaults && format == 0xfffffffdu && R32(args + 40) == 0xffffffffu))
        full = WithMips(data, size, &full_size, c->fpu_cw);
    static const bool check = getenv("WITCHERRE_MATH_CHECK") != nullptr;
    // The file D3DX gets: with its missing levels, without the ones the texture loses.
    uint32_t cut = 0, cut_size = 0, width = 0, height = 0, mips = 0;
    UINT skip = 0;
    if (plain && !R32(args + 24) && R32(args + 56)) {  // usage 0
        cut = DropTopLevels(full ? full : data, full ? full_size : size, &cut_size, &skip);
        if (cut) height = R32((full ? full : data) + 12), width = R32((full ? full : data) + 16), mips = R32(data + 28);
    }
    uint32_t original = 0;  // the texture D3DX makes of the file as it is
    if (check && (full || cut) && !g_decode_dxt && R32(args + 56)) {
        uint32_t saved[16];  // the return address and the arguments: the callee may write over them
        const uint32_t esp = c->esp, out = HeapAlloc(4);
        memcpy(saved, Ptr<uint8_t>(esp), sizeof saved);
        W32(out, 0);
        W32(args + 56, out);
        t_no_skip = true;  // (every level, to compare with)
        __real_f_101f1875(c);
        t_no_skip = false;
        original = R32(out);
        c->esp = esp;
        memcpy(Ptr<uint8_t>(esp), saved, sizeof saved);
        HeapFree(out);
    }
    const uint32_t result = R32(args + 56);
    if (cut) W32(args + 4, cut), W32(args + 8, cut_size);
    else if (full) W32(args + 4, full), W32(args + 8, full_size);
    const bool outer_skip = t_no_skip;
    if (cut) t_no_skip = true;
    t_dxt_surfaces = g_decode_dxt && defaults && format == 0xfffffffdu &&  // D3DFMT_FROM_FILE
                     CopiesDxtBlocks(Ptr<uint8_t>(R32(c->esp + 8)), R32(c->esp + 12));
    const bool outer_astc = t_astc;
    t_astc = g_astc && t_dxt_surfaces && FitsAstc(Ptr<uint8_t>(R32(c->esp + 8)), R32(c->esp + 12));
    __real_f_101f1875(c);
    t_no_skip = outer_skip;
    const bool made = (full || cut) && int32_t(c->eax) >= 0;
    if (full && !g_decode_dxt && made)
        PutSmallLevels(Host<IDirect3DTexture9>(R32(result)), Ptr<uint8_t>(cut ? cut : full));
    if (cut && made) RestoreSize(Host<IDirect3DTexture9>(R32(result)), width, height, skip);
    if (original && made) {
        CompareTextures(Host<IDirect3DTexture9>(original), Host<IDirect3DTexture9>(R32(result)), skip);
        Host<IDirect3DTexture9>(original)->Release();
    }
    t_dxt_surfaces = outer;
    t_astc = outer_astc;
    t_surfaces.clear();
    if (const uint32_t info = R32(args + 48)) {  // D3DXIMAGE_INFO says what the file has
        if (cut) W32(info, width), W32(info + 4, height), W32(info + 12, mips ? mips : 1);
        else if (full) W32(info + 12, 1);
    }
    if (cut) HeapFree(cut);
    if (full) HeapFree(full);
}
