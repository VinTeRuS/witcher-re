// Sampling CPU profiler for finding what is slow on a phone (setting cpu_profile = 1). ITIMER_PROF fires SIGPROF
// every millisecond of process CPU time on whichever thread is running; the handler records the interrupted program
// counter in a lock-free ring. Every 30 s a reporter thread logs the 200 most frequent addresses as offsets into
// libmain.so (64-byte buckets), with their share of the samples. The APK's library is stripped: the offsets are
// turned into function names on the desktop with the unstripped build (tools/prof_report.py), and summed per function.
// A sample outside libmain (libc's memcpy, the driver, DXVK) is charged to its caller inside libmain when the link
// register points there (marked "c" in the log), and every sample counts for its thread.
#include <dlfcn.h>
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

}  // namespace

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
