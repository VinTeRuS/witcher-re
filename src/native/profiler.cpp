// Sampling CPU profiler for finding what is slow on a phone (setting cpu_profile = 1). ITIMER_PROF fires SIGPROF
// every millisecond of process CPU time on whichever thread is running; the handler records the interrupted program
// counter in a lock-free ring. Every 30 s a reporter thread logs the 200 most frequent addresses as offsets into
// libmain.so (64-byte buckets), with their share of the samples. The APK's library is stripped: the offsets are
// turned into function names on the desktop with the unstripped build (tools/prof_report.py), and summed per function.
// A sample outside libmain (libc's memcpy, the driver, DXVK) is charged to its caller inside libmain when the link
// register points there (marked "c" in the log), and every sample counts for its thread.
#include <dirent.h>
#include <dlfcn.h>
#include <sched.h>
#include <time.h>
#include <cstdlib>
#include <map>
#include <sys/syscall.h>
#ifndef __ANDROID__
#include <execinfo.h>
#endif
#include <cstdio>
#include <cstring>
#include <string>
#include <signal.h>
#include <sys/time.h>
#include <ucontext.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <unordered_map>
#include <vector>

#include "guest.h"

namespace native {

namespace {

constexpr uint32_t kRing = 1u << 16;
std::atomic<uint32_t> g_head{0};
uintptr_t g_ring[kRing];
uint32_t g_tid_ring[kRing];
uintptr_t g_end = 0;  // end of libmain's mapping
uintptr_t g_base = 0;

#ifndef __ANDROID__
// cpu_profile = 2: whole call stacks of the main thread, written every 20 s to cpu_stacks.bin (tools/prof_stacks.py).
constexpr uint32_t kStacks = 24000, kDepth = 72;
uintptr_t (*g_stacks)[kDepth] = nullptr;
std::atomic<uint32_t> g_nstacks{0};
#endif

void OnProf(int, siginfo_t*, void* context) {
#ifndef __ANDROID__
    if (g_stacks) {
        if (gettid() != getpid()) return;
        uint32_t i = g_nstacks.fetch_add(1, std::memory_order_relaxed);
        if (i < kStacks) {
            int n = backtrace(reinterpret_cast<void**>(g_stacks[i]), kDepth);
            for (int k = n; k < int(kDepth); ++k) g_stacks[i][k] = 0;
        }
        return;
    }
#endif
    auto* uc = static_cast<ucontext_t*>(context);
#if defined(__aarch64__)
    uintptr_t pc = uc->uc_mcontext.pc;
#elif defined(__x86_64__)
    uintptr_t pc = uc->uc_mcontext.gregs[REG_RIP];
#else
    uintptr_t pc = 0;
#endif
#if defined(__aarch64__)
    if (pc < g_base || pc >= g_end) {
        uintptr_t lr = uc->uc_mcontext.regs[30];
        if (lr >= g_base && lr < g_end) pc = lr | 1;  // bit 0: charged through the caller
    }
#endif
    uint32_t i = g_head.fetch_add(1, std::memory_order_relaxed);
    g_ring[i & (kRing - 1)] = pc;
    g_tid_ring[i & (kRing - 1)] = uint32_t(gettid());
}

void Report() {
#ifndef __ANDROID__
    while (g_stacks) {
        g_nstacks = 0;
        std::this_thread::sleep_for(std::chrono::seconds(20));
        uint32_t n = std::min(g_nstacks.load(), kStacks);
        if (FILE* f = fopen("cpu_stacks.bin", "wb")) {
            const uint64_t head[2] = {g_base, kDepth};
            fwrite(head, sizeof head, 1, f);
            fwrite(g_stacks, sizeof g_stacks[0], n, f);
            fclose(f);
        }
    }
#endif
    uint32_t seen = 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(20));
        uint32_t head = g_head.load(std::memory_order_relaxed);
        uint32_t n = std::min(head - seen, kRing);
        std::unordered_map<uintptr_t, uint32_t> hist;
        std::unordered_map<uint32_t, uint32_t> threads;
        uint32_t outside = 0;
        for (uint32_t k = head - n; k != head; ++k) {
            uintptr_t pc = g_ring[k & (kRing - 1)];
            ++threads[g_tid_ring[k & (kRing - 1)]];
            if (pc < g_base || pc >= g_end) {
                ++outside;
                continue;
            }
#if !defined(__aarch64__)
            pc &= ~uintptr_t(1);  // the mark exists only on arm64; x86 code has odd addresses
#endif
            uintptr_t off = (pc & ~uintptr_t(1)) - g_base;
            ++hist[(pc & 1) ? (off | 1) : (off & ~uintptr_t(63))];
        }
        {
            std::vector<std::pair<uint32_t, uint32_t>> t;
            for (auto& [tid, c] : threads) t.push_back({c, tid});
            std::sort(t.rbegin(), t.rend());
            std::string tl;
            for (size_t k = 0; k < t.size() && k < 10; ++k) tl += " " + std::to_string(t[k].second) + ":" + std::to_string(t[k].first);
            Log("profile threads:%s", tl.c_str());
        }
        seen = head;
        std::vector<std::pair<uint32_t, uintptr_t>> top;
        for (auto& [off, count] : hist) top.push_back({count, off});
        std::sort(top.rbegin(), top.rend());
        #ifdef __ANDROID__
        const size_t kTop = 200;  // logcat drops long bursts
#else
        const size_t kTop = 6000;
#endif
        if (top.size() > kTop) top.resize(kTop);
        Log("profile: %u samples (%u outside libmain: drivers, libc, DXVK), top buckets:", n, outside);
        std::string line;
        for (auto& [count, off] : top) {
            char item[48];
            snprintf(item, sizeof item, (off & 1) ? " c%lx:%u" : " %lx:%u", (unsigned long)(off & ~uintptr_t(1)), count);
            line += item;
            if (line.size() > 900) {
                Log("profile:%s", line.c_str());
                line.clear();
            }
        }
        if (!line.empty()) Log("profile:%s", line.c_str());
    }
}

// ---- perf lines: the main thread's waits, frame times, other threads ----
std::vector<float> g_frame_times;  // ms; main thread only
std::map<int, int> g_cores;        // cpu -> samples
double g_khz_sum = 0;

uint64_t ReadSchedstat(int tid, uint64_t* run_delay) {  // ns on a CPU; ns runnable but waiting for one
    char path[64];
    snprintf(path, sizeof path, "/proc/self/task/%d/schedstat", tid);
    unsigned long long run = 0, delay = 0;
    if (FILE* f = fopen(path, "r")) {
        if (fscanf(f, "%llu %llu", &run, &delay) != 2) run = delay = 0;
        fclose(f);
    }
    if (run_delay) *run_delay = delay;
    return run;
}

// ---- setting profile = 1: the main thread's own CPU time, sampled ----
constexpr uint32_t kSamples = 1u << 15;  // 160 s at 200 Hz
uintptr_t g_pc[kSamples], g_lr[kSamples];
std::atomic<uint32_t> g_nsamples{0};

void OnSample(int, siginfo_t*, void* context) {  // stores only: the guest code under it may be anywhere
    const auto& mc = static_cast<ucontext_t*>(context)->uc_mcontext;
    const uint32_t i = g_nsamples.load(std::memory_order_relaxed);
#if defined(__aarch64__)
    g_pc[i % kSamples] = mc.pc;
    g_lr[i % kSamples] = mc.regs[30];
#elif defined(__x86_64__)
    g_pc[i % kSamples] = uintptr_t(mc.gregs[REG_RIP]);
#endif
    g_nsamples.store(i + 1, std::memory_order_release);
}

// Exported symbol, or library+offset (to 256 bytes) for tools/syms.py with the unstripped library.
std::string SampleName(uintptr_t pc, bool* game) {
    Dl_info info{};
    char buf[256];
    static void* self = [] { Dl_info d{}; dladdr(reinterpret_cast<void*>(&SampleName), &d); return d.dli_fbase; }();
    if (!pc || !dladdr(reinterpret_cast<void*>(pc), &info) || !info.dli_fname) return "?";
    if (game) *game = info.dli_fbase == self;
    const char* lib = strrchr(info.dli_fname, '/');
    lib = lib ? lib + 1 : info.dli_fname;
    if (info.dli_sname) snprintf(buf, sizeof buf, "%s!%s", lib, info.dli_sname);
    else snprintf(buf, sizeof buf, "%s+0x%lx", lib, (unsigned long)((pc - reinterpret_cast<uintptr_t>(info.dli_fbase)) & ~uintptr_t(255)));
    return buf;
}

void SampleReport() {
    uint32_t seen = 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(60));
        const uint32_t head = g_nsamples.load(std::memory_order_acquire), n = std::min(head - seen, kSamples);
        seen = head;
        if (!n) continue;
        std::unordered_map<std::string, uint32_t> hist;
        for (uint32_t k = head - n; k != head; ++k) {
            bool game = false;
            std::string name = SampleName(g_pc[k % kSamples], &game);
            // libc, DXVK, the driver: say who called (arm64; lr is the caller while a leaf like memcpy runs)
            if (!game && g_lr[k % kSamples]) name += " <- " + SampleName(g_lr[k % kSamples], nullptr);
            ++hist[name];
        }
        std::vector<std::pair<uint32_t, std::string>> top;
        for (auto& [name, count] : hist) top.push_back({count, name});
        std::sort(top.rbegin(), top.rend());
        Log("profile main: %u samples, share of the main thread's CPU time:", n);
        for (size_t k = 0; k < top.size() && k < 40; ++k) Log("profile main: %5.1f%% %s", 100.0 * top[k].first / n, top[k].second.c_str());
    }
}

void StartSampler() {
    struct sigaction sa {};
    sa.sa_sigaction = OnSample;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGPROF, &sa, nullptr);
    sigevent ev {};
    ev.sigev_notify = SIGEV_THREAD_ID;
    ev.sigev_signo = SIGPROF;
#ifndef sigev_notify_thread_id
#define sigev_notify_thread_id _sigev_un._tid
#endif
    ev.sigev_notify_thread_id = gettid();
    timer_t timer;
    itimerspec t {};
    t.it_value.tv_nsec = t.it_interval.tv_nsec = 5000000;  // of this thread's CPU time: it does not fire while it waits
    if (timer_create(CLOCK_THREAD_CPUTIME_ID, &ev, &timer) || timer_settime(timer, 0, &t, nullptr)) {
        Log("profile: no CPU-time timer");
        return;
    }
    std::thread(SampleReport).detach();
    Log("profile: sampling the main thread every 5 ms of its CPU time");
}

}  // namespace

thread_local bool tl_main_thread = false;
uint64_t g_wait_ns[kWaitCauses], g_wait_count[kWaitCauses];

void PerfMainThread() {
    static bool once = false;
    if (once) return;
    once = true;
    tl_main_thread = true;
    CtxSlotForThisThread();
    if (SettingInt("profile", 0) && !SettingInt("cpu_profile", 0)) StartSampler();  // both use SIGPROF
}

// End of a frame on the main thread. What a slow one did: with `profile` its top functions in the log, with
// cpu_profile = 2 its call stacks in slow_<frame>.bin (tools/prof_stacks.py).
void PerfSlowFrame(uint64_t frame, bool slow) {
    static uint32_t first = 0;
#ifndef __ANDROID__
    if (g_stacks) {
        const uint32_t end = std::min(g_nstacks.load(), kStacks);
        if (slow && end > first) {
            if (FILE* f = fopen(("slow_" + std::to_string(frame) + ".bin").c_str(), "wb")) {
                const uint64_t head[2] = {g_base, kDepth};
                fwrite(head, sizeof head, 1, f);
                fwrite(g_stacks[first], sizeof g_stacks[0], end - first, f);
                fclose(f);
            }
        }
        first = end;
        return;
    }
#endif
    const uint32_t head = g_nsamples.load(std::memory_order_acquire), n = std::min(head - first, kSamples);
    first = head;
    if (!slow || !n) return;
    std::vector<uintptr_t> pcs;
    for (uint32_t k = head - n; k != head; ++k) pcs.push_back(g_pc[k % kSamples]);
    // Named on another thread: a dladdr per sample made the frame after every slow one slow as well.
    std::thread([frame, n, pcs = std::move(pcs)] {
    std::unordered_map<std::string, uint32_t> hist;
    for (uintptr_t pc : pcs) ++hist[SampleName(pc, nullptr)];
    std::vector<std::pair<uint32_t, std::string>> top;
    for (auto& [name, count] : hist) top.push_back({count, name});
    std::sort(top.rbegin(), top.rend());
    std::string line;
    for (size_t k = 0; k < top.size() && k < 12; ++k) line += " " + std::to_string(100 * top[k].first / n) + "% " + top[k].second;
    Log("slow frame %llu:%s", (unsigned long long)frame, line.c_str());
    }).detach();
}

void PerfFrameTick() {
    if (!tl_main_thread) return;
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    g_frame_times.push_back(std::chrono::duration<float, std::milli>(now - last).count());
    last = now;
    static uint32_t n = 0;
    if (++n % 16) return;
    const int cpu = sched_getcpu();
    if (cpu < 0) return;
    ++g_cores[cpu];
    char path[80];
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", cpu);
    if (FILE* f = fopen(path, "r")) {
        double khz = 0;
        if (fscanf(f, "%lf", &khz) == 1) g_khz_sum += khz;
        fclose(f);
    }
}

void PerfReport(double frames) {
    if (!tl_main_thread || g_frame_times.empty()) return;
    static const char* const kNames[kWaitCauses] = {"d3d-queue", "present", "fps-limit", "lock", "query", "sleep", "object", "critsec"};
    static uint64_t last_ns[kWaitCauses], last_count[kWaitCauses], last_run = 0, last_delay = 0;
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const double wall = std::chrono::duration<double, std::milli>(now - last).count();
    last = now;
    uint64_t delay = 0;
    const uint64_t run = ReadSchedstat(int(gettid()), &delay);
    std::string line;
    char item[96];
    for (int i = 0; i < kWaitCauses; ++i) {
        snprintf(item, sizeof item, " %s %.2f/%.2f", kNames[i], (g_wait_ns[i] - last_ns[i]) / 1e6 / frames, (g_wait_count[i] - last_count[i]) / frames);
        line += item;
        last_ns[i] = g_wait_ns[i];
        last_count[i] = g_wait_count[i];
    }
    std::vector<float>& t = g_frame_times;
    std::sort(t.begin(), t.end());
    Log("perf: frame time p50 %.1f p95 %.1f max %.1f ms; main thread a frame: not running %.2f ms (of it waiting for a core %.2f); waits ms/count:%s",
        t[t.size() / 2], t[t.size() * 95 / 100], t.back(), (wall - (run - last_run) / 1e6) / frames, (delay - last_delay) / 1e6 / frames,
        line.c_str());
    last_run = run;
    last_delay = delay;
    t.clear();
    // D3D worker and DXVK threads: CPU a frame, summed by name.
    static std::unordered_map<int, uint64_t> last_cpu;
    std::map<std::string, double> by_name, others;  // others: what the phone's "all threads" holds besides these
    if (DIR* d = opendir("/proc/self/task")) {
        while (dirent* e = readdir(d)) {
            const int tid = atoi(e->d_name);
            if (tid <= 0) continue;
            char path[64], name[32] = "";
            snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
            if (FILE* f = fopen(path, "r")) {
                if (!fgets(name, sizeof name, f)) name[0] = 0;
                fclose(f);
            }
            name[strcspn(name, "\n")] = 0;
            const uint64_t ns = ReadSchedstat(tid, nullptr);
            const bool ours = !strncmp(name, "dxvk", 4) || !strncmp(name, "d3d", 3);
            if (tid != int(gettid())) (ours ? by_name : others)[name] += (ns - last_cpu[tid]) / 1e6 / frames;
            last_cpu[tid] = ns;
        }
        closedir(d);
    }
    line.clear();
    for (auto& [name, ms] : by_name) {
        snprintf(item, sizeof item, " %s %.2f", name.c_str(), ms);
        line += item;
    }
    std::vector<std::pair<double, std::string>> top;
    for (auto& [name, ms] : others) top.push_back({ms, name});
    std::sort(top.rbegin(), top.rend());
    std::string rest;
    for (size_t k = 0; k < top.size() && k < 8 && top[k].first >= 0.05; ++k) {
        snprintf(item, sizeof item, " %s %.2f", top[k].second.c_str(), top[k].first);
        rest += item;
    }
    Log("perf: CPU ms a frame, other threads:%s", rest.c_str());
    std::string cores;
    int total = 0;
    for (auto& [cpu, c] : g_cores) total += c;
    for (auto& [cpu, c] : g_cores) {
        snprintf(item, sizeof item, " %d:%d%%", cpu, 100 * c / total);
        cores += item;
    }
    Log("perf: CPU ms a frame:%s; main thread on core%s, %.2f GHz", line.c_str(), cores.c_str(), total ? g_khz_sum / total / 1e6 : 0.0);
    g_cores.clear();
    g_khz_sum = 0;
}

void StartProfiler() {
    if (!SettingInt("cpu_profile", 0)) return;
    Dl_info info;
    if (dladdr(reinterpret_cast<void*>(&StartProfiler), &info) && info.dli_fbase)
        g_base = reinterpret_cast<uintptr_t>(info.dli_fbase);
    g_end = 0;  // the last mapping of the game module (libmain.so on Android, witcher-native on the PC)
    if (FILE* f = fopen("/proc/self/maps", "r")) {  // the last mapping of libmain.so
        char line[512];
        while (fgets(line, sizeof line, f)) {
            unsigned long lo, hi;
            if ((strstr(line, "libmain") || strstr(line, "witcher-native")) && sscanf(line, "%lx-%lx", &lo, &hi) == 2 && lo >= g_base) g_end = hi;
        }
        fclose(f);
    }
#ifndef __ANDROID__
    if (SettingInt("cpu_profile", 0) == 2) {
        void* warm[4];
        backtrace(warm, 4);  // loads the unwinder outside the signal handler
        g_stacks = new uintptr_t[kStacks][kDepth]();
    }
#endif
    struct sigaction sa {};
    sa.sa_sigaction = OnProf;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGPROF, &sa, nullptr);
    itimerval t {};
    t.it_interval.tv_usec = 1000;
    t.it_value.tv_usec = 1000;
    setitimer(ITIMER_PROF, &t, nullptr);
    std::thread(Report).detach();
    Log("profiler: sampling every 1 ms of CPU time, module base %lx", (unsigned long)g_base);
}

}  // namespace native
