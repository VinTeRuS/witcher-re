// Native host entry point: replaces Windows' process startup for witcher.exe. Maps the exe into guest memory at its
// preferred base, gives the main thread its TEB and static TLS, runs the TLS callbacks and then the exe's own entry
// point (the MSVC CRT startup, which calls WinMain). From there the game drives itself: it creates its window,
// runs its message loop (user32.cpp turns SDL events into window messages) and ends through ExitProcess.
#include <SDL2/SDL.h>
#include <SDL2/SDL_main.h>  // Android: main() becomes SDL_main, called by SDLActivity
#include <dirent.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <ucontext.h>
#include <unwind.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <android/log.h>
#include <jni.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "cores.h"
#include "guest.h"
#include "tso_fault.h"
#include "ui_fonts.h"
#include "win.h"

namespace native {

const char* g_game_dir = nullptr;
#ifdef WITCHERRE_PGO_GEN
extern "C" void __llvm_profile_set_filename(const char*);
#endif
const char* g_data_dir = nullptr;  // Android: the app's external files folder (logs, ini, saves)

namespace {
std::mutex g_log_mutex;
FILE* g_log = nullptr;
}  // namespace

void Log(const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    va_list ap;
    va_start(ap, fmt);
#ifdef __ANDROID__
    __android_log_vprint(ANDROID_LOG_INFO, "witcherre", fmt, ap);
#else
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
#endif
    va_end(ap);
    if (g_log) {
        va_start(ap, fmt);
        vfprintf(g_log, fmt, ap);
        va_end(ap);
        fputc('\n', g_log);
        fflush(g_log);
    }
}

void VulkanDriverAbandon();  // vulkan_driver.cpp
void VulkanDriverCrashed();

namespace {

// Crash report: the fault and the faulting code's library + offset go to the log (and logcat), then the previous
// handler (Android's debuggerd) takes over. Without it a crash on a user's phone just cuts the log off. Formatting
// is not strictly async-signal-safe, which is acceptable for a process that is dying anyway.
struct sigaction g_old_actions[32];

void CrashWrite(const char* text) {
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_ERROR, "witcherre", text);
#else
    write(2, text, strlen(text));
    write(2, "\n", 1);
#endif
    if (g_log) {
        int fd = fileno(g_log);
        write(fd, text, strlen(text));
        write(fd, "\n", 1);
        fsync(fd);
    }
}

void DescribeAddress(char* out, size_t size, const char* what, uintptr_t address) {
    Dl_info info{};
    if (address && dladdr(reinterpret_cast<void*>(address), &info) && info.dli_fname) {
        const char* lib = strrchr(info.dli_fname, '/');
        snprintf(out, size, "crash: %s %#lx = %s+%#lx (%s)", what, (unsigned long)address, lib ? lib + 1 : info.dli_fname,
                 (unsigned long)(address - reinterpret_cast<uintptr_t>(info.dli_fbase)),
                 info.dli_sname ? info.dli_sname : "?");
    } else {
        snprintf(out, size, "crash: %s %#lx", what, (unsigned long)address);
    }
}

#if defined(__aarch64__)
// Generated code built with RECOMP_TSO_FAULT faults on unaligned data: do the access here and go on behind it.
bool EmulateUnaligned(siginfo_t* info, void* context) {
    if (info->si_code != BUS_ADRALN) return false;
    auto& mc = static_cast<ucontext_t*>(context)->uc_mcontext;
    uint32_t insn;
    memcpy(&insn, reinterpret_cast<void*>(mc.pc), 4);
    if (!RecompTsoEmulate(insn, reinterpret_cast<uint64_t*>(mc.regs), mc.sp)) return false;
    // Every fault costs microseconds: functions that show up here often belong into UNALIGNED (tools/recomp/game.py).
    // The log is safe to use, only guest code gets here.
    static std::atomic<uint64_t> count{0};
    const uint64_t n = count.fetch_add(1, std::memory_order_relaxed) + 1;
    if ((n & (n - 1)) == 0) {
        char line[512];
        DescribeAddress(line, sizeof(line), "pc", mc.pc);
        Log("unaligned access %llu, %s", (unsigned long long)n, line + strlen("crash: "));
    }
    // Each instruction that got here 1000 times once: the powers of two above only show the busiest one.
    static struct { uint64_t pc; uint32_t hits; } seen[256];
    auto& slot = seen[(mc.pc >> 2) % 256];
    if (slot.pc != mc.pc) slot = {mc.pc, 0};
    if (++slot.hits == 1000) {
        char line[512];
        DescribeAddress(line, sizeof(line), "pc", mc.pc);
        Log("unaligned access, 1000 times: %s", line + strlen("crash: "));
    }
    mc.pc += 4;
    return true;
}
#endif

void OnCrash(int sig, siginfo_t* info, void* context) {
#if defined(__aarch64__)
    if (sig == SIGBUS && EmulateUnaligned(info, context)) return;
#endif
    VulkanDriverCrashed();  // a crash before the driver is confirmed: auto mode avoids Turnip next time
    char line[512];
    snprintf(line, sizeof(line), "crash: signal %d (%s) code %d addr %p on tid %d", sig, strsignal(sig), info->si_code,
             info->si_addr, int(gettid()));
    CrashWrite(line);
#if defined(__aarch64__)
    const auto& mc = static_cast<ucontext_t*>(context)->uc_mcontext;
    DescribeAddress(line, sizeof(line), "pc", mc.pc);
    CrashWrite(line);
    DescribeAddress(line, sizeof(line), "lr", mc.regs[30]);
    CrashWrite(line);
#elif defined(__x86_64__)
    DescribeAddress(line, sizeof(line), "pc", static_cast<ucontext_t*>(context)->uc_mcontext.gregs[REG_RIP]);
    CrashWrite(line);
#endif
    // The callers: for abort() the pc and lr above are both in libc, the caller that gave up is further up.
    struct Walk {
        char* line;
        size_t size;
        int depth;
    } walk = {line, sizeof(line), 0};
    _Unwind_Backtrace(
        [](_Unwind_Context* ctx, void* arg) -> _Unwind_Reason_Code {
            auto* w = static_cast<Walk*>(arg);
            uintptr_t pc = _Unwind_GetIP(ctx);
            if (!pc || w->depth >= 24) return _URC_END_OF_STACK;
            char what[16];
            snprintf(what, sizeof(what), "#%02d", w->depth++);
            DescribeAddress(w->line, w->size, what, pc);
            CrashWrite(w->line);
            return _URC_NO_REASON;
        },
        &walk);
    sigaction(sig, &g_old_actions[sig], nullptr);
    if (info->si_code <= 0) raise(sig);  // sent by kill/tgkill/abort: deliver again; a real fault re-runs on return
}

void InstallCrashHandler() {
    struct sigaction sa {};
    sa.sa_sigaction = OnCrash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(sig, &sa, &g_old_actions[sig]);
}

}  // namespace

std::string TakeIoStats();   // kernel32.cpp
std::string ArenaUsage();    // memory.cpp

void Fatal(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    Log("FATAL: %s", buf);
    VulkanDriverAbandon();  // not the driver's fault: the next start keeps trying Turnip
#ifdef __ANDROID__
    // An exit is not a crash to Android: without this the app just vanished (SetupActivity says so on the next start).
    if (g_data_dir)
        if (FILE* f = fopen((std::string(g_data_dir) + "/exit_reason.txt").c_str(), "w")) fputs("70", f), fclose(f);
#endif
    _exit(70);
}

// A start that cannot go on: tell the user and end the process. Returning from main would let SDL run main again in
// the same process, on top of this run's guest memory.
[[noreturn]] void StartupFailure(const char* what) {
    Log("startup failed: %s", what);
    VulkanDriverAbandon();
    std::string msg = std::string(what) + "\n\nDetails are in witcher-native.log.";
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "The Witcher", msg.c_str(), nullptr);
    _exit(1);
}

uint32_t HostWindow();  // user32.cpp
void InitClientSize(int window_w, int window_h);
void StartDebugConsole();
void StartWatchdog(std::atomic<uint64_t>* frames);  // watchdog.cpp
extern std::atomic<uint64_t> g_frames;  // d3d9.cpp
void InitD3D9Bridge();  // d3d9.cpp
void SelectVulkanDriver();  // vulkan_driver.cpp
void VulkanDriverConfirm();
void InitInput();  // input.cpp
void StartProfiler();  // profiler.cpp
void ForwardInput(const SDL_Event& e);
void InjectKey(SDL_Scancode sc, bool down);
extern SDL_Window* g_sdl_window;

}  // namespace native


// ---- performance counters and frame limiter (read by the on-screen overlay through JNI) ----
namespace native {
std::atomic<float> g_fps{0}, g_frame_ms{0};
std::atomic<int> g_fps_limit{-1};  // set in the settings panel while playing (0 = none); -1: the ini's value

static long ResidentMiB() {
    long pages = 0, resident = 0;
    if (FILE* f = fopen("/proc/self/statm", "r")) {
        if (fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0;
        fclose(f);
    }
    return resident * (sysconf(_SC_PAGESIZE) / 1024) / 1024;
}
}  // namespace native


// big.LITTLE: keep the engine's main thread on the fast cores (cores.h). The scheduler usually gets there by itself,
// but a frame-bound thread that waits on the GPU looks idle to it now and then and lands on a small core for a while.
// Setting big_cores (Android default 1).
#ifdef __ANDROID__
// The main thread takes the cores with at least half the largest capacity. The threads next to it may use every core
// but the little ones: a Tensor G1 has 160/498/1024, and at 50 % six busy threads shared its two largest cores.
constexpr int kMainCores = 50, kHelperCores = 0;
static bool PinMask(int tid, const char* what, uint64_t mask, int n) {
    int big = 0;
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int i = 0; i < n; ++i) {
        if (mask >> i & 1) {
            CPU_SET(i, &set);
            ++big;
        }
    }
    int r = sched_setaffinity(tid, sizeof(set), &set);
    native::Log("thread %d%s%s pinned to %d of %d cores%s", tid, what ? " " : "", what ? what : "", big, n, r == 0 ? "" : " (failed)");
    return r == 0;
}
static bool PinTid(int tid, const char* what, int percent) {
    int n = 0;
    const uint64_t mask = native::DeviceCoreMask(percent, &n);
    return mask && PinMask(tid, what, mask, n);
}
static bool BigCoresAllowed() {
    // battery_saver: the scheduler picks the cores (the biggest ones draw several times the power per clock)
    return native::SettingInt("big_cores", 1) && !native::SettingInt("battery_saver", 0);
}
#endif

void PinToBigCores(const char* helper) {  // helper: the name of a thread next to the main one, or null
#ifdef __ANDROID__
    if (BigCoresAllowed()) PinTid(int(gettid()), helper, helper ? kHelperCores : kMainCores);
#endif
}

// Once a second from Present, on the main thread: when the thermal limiter has made the biggest cores slower than the
// next ones, the main thread moves to those, and back when the big ones recover (cores.h MainCores).
void FollowCpuLimits() {
#ifdef __ANDROID__
    if (!BigCoresAllowed()) return;
    static const native::Cores c = native::ReadCores();
    static const uint64_t all = c.n < 64 ? (1ull << c.n) - 1 : ~0ull;
    // CoreMask's 0 is "not pinned": every core
    static const uint64_t base = [] { uint64_t m = native::CoreMask(c.rank(), c.n, kMainCores, c.from_freq); return m ? m : all; }();
    static const uint64_t fast = [] { uint64_t m = native::CoreMask(c.rank(), c.n, kHelperCores, c.from_freq); return m ? m : all; }();
    static uint64_t now = base;
    int64_t speed[64] = {};
    for (int i = 0; i < c.n; ++i)
        speed[i] = native::AllowedSpeed(native::ReadCpu(i, "cpufreq/scaling_max_freq"), c.cap[i], c.freq[i], c.from_freq);
    const uint64_t want = native::MainCores(c.rank(), speed, c.n, base, fast, now);
    if (want == now) return;
    now = want;
    PinMask(int(gettid()), want == base ? "(big cores recovered)" : "(big cores throttled)", want, c.n);
#endif
}

namespace native { void PerfHintAddThread(int tid); }  // perf_hint.cpp
// DXVK's own threads feed the GPU: dxvk-cs records every D3D call the render thread makes into Vulkan commands,
// dxvk-submit/dxvk-queue submit and present. On a small core they starve the GPU between passes (passes of 0-6
// draws that take 0.5-6 ms on the GPU's clock). Called from Present every 2 s until all four are found: each goes on
// the fast cores and into the performance hint session. Setting dxvk_big_cores (Android default 1).
void PinDxvkThreads() {
#ifdef __ANDROID__
    static const bool on = BigCoresAllowed() && native::SettingInt("dxvk_big_cores", 1);
    static int found = 0, scans = 0;
    static std::vector<int> done;
    if (!on || found >= 4 || scans > 60) return;
    static auto last = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(2)) return;
    last = now;
    ++scans;
    DIR* d = opendir("/proc/self/task");
    if (!d) return;
    while (dirent* e = readdir(d)) {
        int tid = atoi(e->d_name);
        if (tid <= 0 || std::find(done.begin(), done.end(), tid) != done.end()) continue;
        char path[64], name[32] = "";
        snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
        if (FILE* f = fopen(path, "r")) {
            if (!fgets(name, sizeof name, f)) name[0] = 0;
            fclose(f);
        }
        name[strcspn(name, "\n")] = 0;
        if (strcmp(name, "dxvk-cs") && strcmp(name, "dxvk-submit") && strcmp(name, "dxvk-queue") && strcmp(name, "dxvk-frame")) continue;
        done.push_back(tid);
        ++found;
        static const bool light = [] { int n = 0; return native::PinLightThreads(native::DeviceCoreMask(kHelperCores, &n)); }();
        if (light || !strcmp(name, "dxvk-cs"))
            PinTid(tid, name, kHelperCores);
        else
            native::Log("thread %d %s not pinned (two fast cores)", tid, name);
        native::PerfHintAddThread(tid);
    }
    closedir(d);
#endif
}

using namespace native;

#ifdef __ANDROID__
// DXVK and FAudio report errors on stderr, which goes nowhere in an app: forward it to logcat (tag witcherre-err).
static void RedirectStderrToLogcat() {
    static int fds[2];
    if (pipe(fds) != 0) return;
    dup2(fds[1], 2);
    setvbuf(stderr, nullptr, _IOLBF, 0);
    std::thread([] {
        char buf[1024];
        std::string line;
        for (ssize_t n; (n = read(fds[0], buf, sizeof(buf))) > 0;) {
            for (ssize_t i = 0; i < n; ++i) {
                if (buf[i] == '\n') {
                    __android_log_write(ANDROID_LOG_WARN, "witcherre-err", line.c_str());
                    line.clear();
                } else {
                    line += buf[i];
                }
            }
        }
    }).detach();
}
#endif

// The port's credit. On Android the Java side hands over its own copy (SetupActivity.CREDIT); a build where either
// was removed or changed does not start.
constexpr const char* kCredit = "The Witcher Android port by VinTeRuS";

static int RunGame(int argc, char** argv);

int main(int argc, char** argv) {
#ifdef __ANDROID__
    // SDL_main runs on a Java thread with about 1 MiB of stack; the recompiled code recurses far deeper.
    static int code = 0;
    pthread_t engine;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64u << 20);
    static std::pair<int, char**> args;
    args = {argc, argv};
    if (pthread_create(&engine, &attr, [](void*) -> void* { code = RunGame(args.first, args.second); return nullptr; }, nullptr) != 0)
        return 1;
    pthread_join(engine, nullptr);
    return code;
#else
    return RunGame(argc, argv);
#endif
}

static int RunGame(int argc, char** argv) {
#ifdef __ANDROID__
    RedirectStderrToLogcat();
    setenv("DXVK_LOG_LEVEL", "info", 0);
    if (const char* credit = getenv("WITCHERRE_CREDIT"); !credit || strcmp(credit, kCredit) != 0) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, kCredit,
                                 "This build of the The Witcher Android port was modified: the author's credit is missing.\n"
                                 "The port is made by VinTeRuS (Telegram channel @vinterusports)",
                                 nullptr);
        return 1;
    }
#endif
    // The game root: the folder with witcher.exe in System/ and the archives in Data/ (C:\Game for the guest).
    g_game_dir = argc > 1 ? argv[1] : getenv("WITCHERRE_GAME");
#ifdef __ANDROID__
    // Logs, witcherre.ini, saves (native_c) and the DXVK caches live in the app's external files folder
    // (/sdcard/Android/data/com.witcherre.game/files); the game is <that folder>/game unless SetupActivity found it
    // elsewhere (WITCHERRE_GAME).
    static std::string android_game;
    const char* base = SDL_AndroidGetExternalStoragePath();
    if (!base) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, kCredit, SDL_GetError(), nullptr);
        return 1;
    }
    if (chdir(base) != 0) return 1;
    g_data_dir = base;
#ifdef WITCHERRE_PGO_GEN
    __llvm_profile_set_filename((std::string(base) + "/witcher.profraw").c_str());
#endif
    setenv("DXVK_STATE_CACHE_PATH", base, 0);
    setenv("DXVK_LOG_PATH", base, 0);
    if (!g_game_dir) {
        android_game = std::string(base) + "/game";
        g_game_dir = android_game.c_str();
    }
    if (std::string exe = std::string(g_game_dir) + "/System/witcher.exe"; access(exe.c_str(), R_OK) != 0) {
        std::string msg = "Cannot read " + exe + " (" + strerror(errno) + ").\nCopy the game files there.";
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, kCredit, msg.c_str(), nullptr);
        return 1;
    }
#endif
    if (!g_game_dir) {
        fprintf(stderr, "usage: %s <game directory>\n", argv[0]);
        return 2;
    }
    rename("witcher-native.log", "witcher-native.prev.log");  // the previous run's log survives one restart
    g_log = fopen("witcher-native.log", "w");
    InstallCrashHandler();
    Log("%s - build %s %s", kCredit, __DATE__, __TIME__);
    // SetupActivity: folders or files another app created in the data folder (FolderRepair.java).
    if (const char* s = getenv("WITCHERRE_STORAGE")) Log("storage: %s", s);
    InitGuestMemory();
    if (!PageAlloc(kExtraReserve, kExtraBase)) Fatal("cannot reserve the extra image address range");
    GuestThread* main_thread = AttachThread(0x989680);  // the exe's SizeOfStackReserve
    StartProfiler();  // cpu_profile = 1: sampled hot spots in the log
    // ADPF: the frame budget from fps_limit (60 when unlimited); Present reports each frame's work (d3d9.cpp).
    {
        int limit = SettingInt("fps_limit", kDefaultFpsLimit);
        PerfHintStart(limit > 0 ? limit : 60);
    }
    InitD3D9Bridge();
    setenv("DXVK_WSI_DRIVER", "SDL2", 0);  // DXVK native: the HWNDs we pass are SDL windows
    {  // the cores, for reports: which the port calls fast decides where its threads go (cores.h)
        const native::Cores cores = native::ReadCores();
        std::string list;
        for (int i = 0; i < cores.n; ++i) list += " " + std::to_string(cores.cap[i]) + "@" + std::to_string(cores.freq[i] / 1000);
        const uint64_t fast = native::CoreMask(cores.rank(), cores.n, 0, cores.from_freq);
        native::Log("cpu: %d cores, capacity@MHz%s; fast (not little) mask %llx", cores.n, list.c_str(), (unsigned long long)fast);
    }
    SelectVulkanDriver();
    if (SettingInt("present_stats", 0)) setenv("DXVK_PRESENT_STATS", "1", 0);
    if (std::string hud = Setting("dxvk_hud", ""); !hud.empty()) setenv("DXVK_HUD", hud.c_str(), 1);
    {
        // Our DXVK 2.x: memory chunks of 16 MiB at most, so that less is allocated than used (older DXVKs ignore the
        // key). The user's dxvk_config comes after it and wins.
        std::string dc = "dxvk.maxMemoryChunkSize=16," + Setting("dxvk_config", "");
        for (char& ch : dc) ch = ch == ',' ? ';' : ch;
        setenv("DXVK_CONFIG", dc.c_str(), 0);
    }
#ifdef __ANDROID__
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#endif
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) != 0) Fatal("SDL_Init: %s", SDL_GetError());
    // The window exists before the game asks for one: CreateWindowExW hands out this one (user32.cpp).
    g_sdl_window = SDL_CreateWindow("The Witcher - port by VinTeRuS", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                    SettingInt("window_width", 1280), 720,  // 1600 = a 20:9 phone, for desktop tests
                                    SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE
#ifdef __ANDROID__
                                        | SDL_WINDOW_FULLSCREEN
#endif
    );
    if (!g_sdl_window) Fatal("SDL_CreateWindow: %s", SDL_GetError());
    int window_w, window_h;
    SDL_GetWindowSize(g_sdl_window, &window_w, &window_h);
#ifdef __ANDROID__
    SDL_DisplayMode mode;  // the window becomes the whole screen; its size is not known yet
    if (SDL_GetDesktopDisplayMode(0, &mode) == 0) {
        window_w = mode.w > mode.h ? mode.w : mode.h;  // landscape
        window_h = mode.w > mode.h ? mode.h : mode.w;
    }
#endif
    InitClientSize(window_w, window_h);
    StartDebugConsole();

    // gui_scale: the size of the game's text, 1 = as the game ships it (ui_fonts.h).
#ifdef __ANDROID__
    const char* gui_scale = "1.4";
#else
    const char* gui_scale = "1";
#endif
    if (!WriteUiFonts(g_game_dir, std::strtof(Setting("gui_scale", gui_scale).c_str(), nullptr)))
        Log("gui_scale: font tables in Data/ not written");

    std::string exe = std::string(g_game_dir) + "/System/witcher.exe";
    if (!LoadImage(exe.c_str(), &g_engine, kEngineBase)) StartupFailure("Cannot load witcher.exe.");
    g_engine_lo = g_engine.base;
    g_engine_hi = g_engine.base + g_engine.size;
    SetupStaticTls(main_thread);  // the main thread was attached before the exe (and its TLS template) existed

    StartWatchdog(&g_frames);  // counted by Present (d3d9.cpp)
    // TLS callbacks (DLL_PROCESS_ATTACH), as the Windows loader runs them before the entry point.
    for (uint32_t cb = g_static_tls.callbacks; cb && R32(cb); cb += 4) {
        Log("TLS callback %08x", R32(cb));
        GuestCall(R32(cb), {g_engine.base, 1, 0});
    }
    Log("entry point %08x", g_engine.entry);
    uint32_t code = GuestCall(g_engine.entry, {});
    // The CRT startup normally leaves through ExitProcess; returning means it gave up.
    Log("entry point returned %u", code);
    return int(code);
}
