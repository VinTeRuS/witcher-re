// Hang diagnostics: when the main loop stops presenting frames for a while, every guest thread is interrupted with a
// signal and logs its native backtrace. The recompiled functions keep their f_<guest address> names in the dynamic
// symbol table, so the log shows where in the engine each thread is (loop, wait, ...). Setting watchdog=0 disables
// it; watchdog_seconds sets the delay (default 10).
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <sys/uio.h>
#include <ucontext.h>
#include <unistd.h>
#include <unwind.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "guest.h"

namespace native {

// The interrupted code's pc, lr and callers, for a signal handler. On arm64 along the frame pointers, which Android
// code keeps: _Unwind_Backtrace checks signed return addresses (autia1716), and on an ARMv9 CPU with FEAT_FPAC a check
// that fails, as it can from inside a signal, is a SIGILL.
int WalkStack(void* context, uintptr_t* pcs, int max) {
    int n = 0;
#if defined(__aarch64__)
    const auto& mc = static_cast<ucontext_t*>(context)->uc_mcontext;
    auto add = [&](uintptr_t pc) {
        pc &= (uintptr_t(1) << 48) - 1;  // without the signature
        if (pc && n < max && !(n && pcs[n - 1] == pc)) pcs[n++] = pc;
        return pc != 0;
    };
    add(mc.pc);
    add(mc.regs[30]);
    for (uintptr_t fp = mc.regs[29], frame[2]; n < max && fp && !(fp & 15); fp = frame[0]) {
        iovec to{frame, sizeof frame}, from{reinterpret_cast<void*>(fp), sizeof frame};
        // through the kernel: a wrong pointer is an error, not a second crash
        if (process_vm_readv(getpid(), &to, 1, &from, 1, 0) != ssize_t(sizeof frame)) break;
        if (!add(frame[1]) || frame[0] <= fp) break;
    }
#else
    (void)context;
    struct Trace {
        uintptr_t* pcs;
        int n, max;
    } t{pcs, 0, max};
    _Unwind_Backtrace(
        [](_Unwind_Context* ctx, void* arg) -> _Unwind_Reason_Code {
            auto* t = static_cast<Trace*>(arg);
            const uintptr_t pc = _Unwind_GetIP(ctx);
            if (!pc || t->n >= t->max) return _URC_END_OF_STACK;
            t->pcs[t->n++] = pc;
            return _URC_NO_REASON;
        },
        &t);
    n = t.n;
#endif
    return n;
}

namespace {

struct Registered {
    pthread_t handle;
    int tid;
};
std::mutex g_mutex;
std::vector<Registered> g_threads;
std::atomic<uint64_t>* g_frames = nullptr;

void OnSignal(int, siginfo_t*, void* context) {
    uintptr_t pcs[24];
    const int n = WalkStack(context, pcs, 24);
    char line[2048];
    int len = snprintf(line, sizeof(line), "watchdog: thread %d:", int(gettid()));
    for (int i = 0; i < n && len < int(sizeof(line)) - 64; ++i) {
        Dl_info info;
        if (dladdr(reinterpret_cast<void*>(pcs[i]), &info) && info.dli_sname) {
            len += snprintf(line + len, sizeof(line) - size_t(len), " %s+%#lx", info.dli_sname,
                            static_cast<unsigned long>(pcs[i] -
                                                       reinterpret_cast<uintptr_t>(info.dli_saddr)));
        } else {
            len += snprintf(line + len, sizeof(line) - size_t(len), " %p", reinterpret_cast<void*>(pcs[i]));
        }
    }
    Log("%s", line);
}

void Run(int seconds) {
    uint64_t last = g_frames->load();
    int still = 0;
    bool reported = false;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        uint64_t now = g_frames->load();
        if (now != last) {
            last = now;
            still = 0;
            reported = false;
            continue;
        }
        if (++still < seconds || reported) continue;
        reported = true;
        Log("watchdog: no frame for %d s (frame %llu), guest thread backtraces:", seconds, (unsigned long long)now);
        std::vector<Registered> threads;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            threads = g_threads;
        }
        for (const Registered& r : threads) {
            tgkill(getpid(), r.tid, SIGUSR2);  // by tid: a thread that has exited is just skipped (ESRCH)
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    }
}

}  // namespace

void RegisterGuestThread() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_threads.push_back({pthread_self(), int(gettid())});
}

void StartWatchdog(std::atomic<uint64_t>* frames) {
    if (!SettingInt("watchdog", 1)) return;
    g_frames = frames;
    struct sigaction sa {};
    sa.sa_sigaction = OnSignal;
    sa.sa_flags = SA_RESTART | SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR2, &sa, nullptr);
    int seconds = SettingInt("watchdog_seconds", 10);
    std::thread([seconds] { Run(seconds); }).detach();
}

}  // namespace native
