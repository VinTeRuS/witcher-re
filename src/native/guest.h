// Native host (no Wine): runs the recompiled engine in a 64-bit process. Guest memory is a private 4 GiB window of
// the host address space at kGuestBase (RECOMP_FLAT_MEMORY, RECOMP_GUEST_BASE): a guest address is an offset into it.
#pragma once

#include <chrono>
#include <functional>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>

#include "runtime.h"

namespace native {

// ---- logging ----
void Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
// A start that cannot go on: logs, shows `what` to the user and ends the process (main.cpp).
[[noreturn]] void StartupFailure(const char* what);
[[noreturn]] void Fatal(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
// A line for every change of a save (and every failed one in the saves folder): a phone log shows what a save did.
void SaveFileLog(const char* op, const std::string& host, bool ok);

// ---- guest memory (memory.cpp) ----
// Reserves the guest address space. Must run before anything is mapped.
void InitGuestMemory();
// Page-granular allocation (VirtualAlloc). `at` != 0 requests a fixed address. Returns 0 on failure.
uint32_t PageAlloc(uint32_t size, uint32_t at = 0);
void PageFree(uint32_t addr);
int GuestRegionInfo(uint32_t addr, uint32_t* start, uint32_t* end);  // 1 allocated, 0 free, 2 other
// Byte-granular heap (malloc, HeapAlloc, operator new of the host-side shims).
uint32_t HeapAlloc(uint32_t size);
uint32_t HeapAllocZeroed(uint32_t size);
std::string ArenaBlocks();
void HeapFree(uint32_t addr);
uint32_t HeapSize(uint32_t addr);
uint32_t HeapRealloc(uint32_t addr, uint32_t size);

// Guest address <-> host pointer. The guest's NULL stays nullptr (host code tests optional arguments for null).
constexpr uint64_t kGuestBase = RECOMP_GUEST_BASE;
template <typename T>
inline T* Ptr(uint32_t a) { return a ? reinterpret_cast<T*>(static_cast<uintptr_t>(kGuestBase + a)) : nullptr; }
inline char* Str(uint32_t a) { return Ptr<char>(a); }
inline uint32_t Addr(const void* p) {
    return p ? static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p) - kGuestBase) : 0;
}
// Copies a host string into a new guest heap block.
uint32_t GuestStrdup(const char* s);

// ---- threads (thread.cpp) ----
// Per guest thread state: its TEB in guest memory and the Ctx of the code currently running on it.
struct GuestThread {
    uint32_t teb;
    uint32_t stack_lo, stack_hi;
    uint32_t id;
    uint32_t last_error;
    uint32_t current_fiber;  // guest fiber handle (0 when the thread is not a fiber)
};
GuestThread* CurrentThread();
// Creates the guest state for the calling host thread (main thread or a thread started by CreateThread).
GuestThread* AttachThread(uint32_t stack_size);
// A detached host thread with `stack` bytes of stack (thread.cpp): Android's default is about 1 MiB, too little for
// the recompiled code's recursion.
void StartBigThread(size_t stack, std::function<void()> fn);
void ClientSize(int* w, int* h);  // user32.cpp
void VulkanDriverConfirm();  // vulkan_driver.cpp
// Touch (input.cpp); the first two return false without a touch screen.
bool GameCursorPos(int* x, int* y);
bool SetGameCursorPos(int x, int y);
void TouchDrag(int dx, int dy);
bool TouchMode();  // input.cpp: Android, or WITCHERRE_TOUCH=1 on the desktop
bool TouchLook();
int TouchAim();           // 0 nothing, 1 an enemy at the screen centre, 2 an attack now continues the combo
int TouchSigns();         // how many signs Geralt knows, -1 unknown
int TouchBelt();   // a potion in a quick slot: 1, 0, -1 unknown
extern std::atomic<bool> g_aim_help;  // input.cpp: an enemy near the centre counts as being in it
extern std::atomic<uint64_t> g_aim_calls, g_aim_ns;
bool AimHeld();
void TouchButton(int button, bool down);
void TouchPoint(int x, int y);
void TouchNav(int x, int y, int dir);  // dir as below
int TouchNavResult();
void PumpTouch();
// guinav.cpp: the d-pad in menus. Dir 0 left, 1 right, 2 up, 3 down; points are GUI pixels, y from the bottom.
constexpr int64_t kNavPending = -1, kNavStay = -2, kNavStep = -3;  // or y << 16 | x
void GuiNavRequest(int x, int y, int dir);
int64_t GuiNavAnswer();
void GuiNavPump(bool cursor_view);
// Hang diagnostics (watchdog.cpp): guest threads register themselves; the watchdog watches the frame counter.
void RegisterGuestThread();

// ---- calls into guest code ----
// Calls the recompiled function at `va` with stdcall/cdecl arguments on the current guest thread's stack; returns
// eax (edx in *edx_out when given). ecx is passed for thiscall.
uint32_t GuestCallFrom(Ctx* c, uint32_t va, std::initializer_list<uint32_t> args);
uint32_t GuestCall(uint32_t va, std::initializer_list<uint32_t> args, uint32_t ecx = 0, uint32_t* edx_out = nullptr);

// ---- imports (imports.cpp) ----
// An import handler runs with the guest return address at [esp] and the arguments above it.
using ImportFn = void (*)(Ctx*);
struct ImportDef {
    const char* dll;    // lower case, e.g. "kernel32.dll"
    const char* name;   // export name, or "#<ordinal>"
    ImportFn fn;
};
// An imported variable: the IAT slot gets the address `address()` returns instead of a thunk.
using DataFn = uint32_t (*)();
struct DataImportDef {
    const char* dll;
    const char* name;
    DataFn address;
};
void RegisterDataImports(const DataImportDef* defs, size_t count);
// Guest address that dispatches to the handler for dll!name (unimplemented ones log and abort when called).
uint32_t ImportThunk(const char* dll, const char* name);
// True and runs the handler when `target` is an import thunk.
bool DispatchImport(Ctx* ctx, uint32_t target);
ImportFn FastImport(uint32_t target);
bool InImportArea(uint32_t target);  // an import thunk: no recompiled function lives there
// True when the host implements dll!name (GetProcAddress: NULL for everything else, as on Windows).
uint32_t DetourImport(uint32_t target, uint32_t detour);  // Detours on an import thunk; returns the trampoline
bool HasImport(const char* dll, const char* name);
void RegisterImports(const ImportDef* defs, size_t count);

// Argument i (0-based) of an import call: [esp + 4 + 4*i].
inline uint32_t Arg(Ctx* c, int i) { return R32(c->esp + 4 + 4 * i); }
inline float ArgF(Ctx* c, int i) { return RF32(c->esp + 4 + 4 * i); }
inline double ArgD(Ctx* c, int i) { return RF64(c->esp + 4 + 4 * i); }
// Return from a stdcall import (callee pops `args` dwords) or a cdecl one (args = 0).
inline void Return(Ctx* c, uint32_t eax, int args = 0) {
    c->eax = eax;
    c->ret_target = Pop32(c);
    c->esp += 4 * args;
}
// x87 return value (st0) for CRT math functions.
inline void ReturnF(Ctx* c, double v) {
    c->st_top = (c->st_top - 1) & 7;
    c->st[c->st_top] = v;
    c->ret_target = Pop32(c);
}

// Each shim module registers its table from a static initializer.
struct ImportRegistrar {
    template <size_t N>
    explicit ImportRegistrar(const ImportDef (&defs)[N]) { RegisterImports(defs, N); }
};

// ---- PE loading (loader.cpp) ----
struct LoadedImage {
    uint32_t base, size, entry;
};
// Maps a PE32 image at `load_base` (0: its preferred base; otherwise base relocations are applied), resolving
// imports to thunks. Returns false when the file is unusable.
bool LoadImage(const char* path, LoadedImage* out, uint32_t load_base = 0);
// witcher.exe sits at its preferred base: guest memory is a window of its own (kGuestBase), so nothing on the host
// competes for low guest addresses, and the recompiled code is generated for that base (no --base).
constexpr uint32_t kEngineBase = 0x00400000u;
// The game's DLLs recompiled as extra images (kernel32.cpp g_extra), relocated into one range reserved at startup.
constexpr uint32_t kExtraBase = 0x10000000u;
constexpr uint32_t kExtraReserve = 0x00800000u;  // 0x10000000..0x10800000
constexpr uint32_t kEngineReserve = 0x01e00000u;  // image (ends at 0x12de000) rounded up; kept out of the arena
uint32_t FindExport(const LoadedImage& image, const char* name);
// Static TLS of the image (IMAGE_TLS_DIRECTORY, absolute addresses): every guest thread gets a copy of the template
// at TEB.ThreadLocalStoragePointer[0] (AttachThread; main.cpp for the main thread, attached before the load).
struct StaticTls {
    uint32_t start, end, index_addr, callbacks, zero_fill;
};
extern StaticTls g_static_tls;
void SetupStaticTls(GuestThread* t);

// Address range of the engine image (thunk following in the dispatcher).
extern uint32_t g_engine_lo, g_engine_hi;

void RunSelfTest();  // runtime.cpp (debug)
uint32_t ExtraDllExport(const char* dll, const char* name);
uint32_t ExtraDllImport(const char* dll, const char* name);  // loader: bind an import to a recompiled image's export  // kernel32.cpp: export of a recompiled extra image

// Directory with the game files (cwd for the engine's relative paths).
extern const char* g_game_dir;
extern const char* g_data_dir;  // Android: the app's external files folder; nullptr elsewhere

// ---- settings (config.cpp): witcherre.ini, overridden by WITCHERRE_<KEY> environment variables ----
std::string Setting(const char* key, const char* def);
int SettingInt(const char* key, int def);

// What the main (rendering) thread waits for, for the perf log lines (profiler.cpp). Wall time of the leaf call that
// can block; other threads are not timed.
enum WaitCause { kWaitQueue, kWaitPresent, kWaitLimit, kWaitLock, kWaitQuery, kWaitSleep, kWaitObject, kWaitCs, kWaitCauses };
// Which thread this is: one register read, without a thread_local
inline uintptr_t ThreadSelf() { return reinterpret_cast<uintptr_t>(__builtin_thread_pointer()); }
extern thread_local bool tl_main_thread;
extern uint64_t g_wait_ns[kWaitCauses], g_wait_count[kWaitCauses];  // written by the main thread only
struct MainWait {
    WaitCause cause;
    std::chrono::steady_clock::time_point t0;
    explicit MainWait(WaitCause c) : cause(c) {
        if (tl_main_thread) t0 = std::chrono::steady_clock::now();
    }
    ~MainWait() {
        if (!tl_main_thread) return;
        g_wait_ns[cause] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        ++g_wait_count[cause];
    }
};
void CtxSlotForThisThread();   // RecompDispatch reaches this thread's context without thread_local
int WalkStack(void* context, uintptr_t* pcs, int max);  // watchdog.cpp: a signal handler's backtrace
void PerfMainThread();         // the calling thread renders: its waits are counted, its CPU time is sampled
void PerfFrameTick();          // every Present of that thread
void PerfSlowFrame(uint64_t frame, double ms);
void PerfReport(double frames);  // with the other perf lines

// fps_limit when witcherre.ini has none: on a phone, frames above 60 only heat it.
#ifdef __ANDROID__
constexpr int kDefaultFpsLimit = 60;
#else
constexpr int kDefaultFpsLimit = 0;
#endif

// Android performance hints (perf_hint.cpp): frame budget and per-frame work for the system's CPU clocking.
void PerfHintStart(int fps_target);
void PerfHintAddThread(int tid);
void PerfHintTarget(int fps_target);
void PerfHintFrame(int64_t work_ns);
void DebugAfterDraw(void* dev);  // d3d9.cpp
extern std::atomic<uint64_t> g_trace_until_ns;
void TraceAdd(uint32_t va);
// runtime.cpp: call tracing of recompiled functions (debug console `fn`)
void TraceClear();
void TraceWatch(uint32_t va, uint32_t addr);
void TraceLog(uint32_t va);
void DebugMouse(int x, int y, bool click);
void HoldCursor(int x, int y);
void MouseMoved();  // a real motion event: GetCursorPos follows the mouse again (user32.cpp)
uint32_t MapVirtualKeyHost(uint32_t code, uint32_t type);
std::string TraceDump(bool reset);  // kernel32.cpp (WITCHERRE_DUMP_PATCHES)

}  // namespace native
