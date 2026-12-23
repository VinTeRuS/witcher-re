// Splits loops over block rows of a texture between a few short-lived threads.
#pragma once
#include <algorithm>
#include <atomic>
#include <thread>

#ifdef __ANDROID__
#include <sched.h>
#include <string.h>
#endif

// fn(first, last) over [0, n) in chunks of `chunk`, from up to four threads (the caller is one). Short loops stay here.
template <class F>
void ParallelRows(unsigned n, unsigned chunk, const F& fn) {
    static const unsigned cores = std::thread::hardware_concurrency();
    const unsigned threads = std::min({4u, cores ? cores : 1u, n / chunk});
    std::atomic<unsigned> next{0};
    auto work = [&] {
        for (unsigned a; (a = next.fetch_add(chunk, std::memory_order_relaxed)) < n;) fn(a, std::min(a + chunk, n));
    };
    std::thread helper[3];
    for (unsigned i = 0; i + 1 < threads; ++i) {
        helper[i] = std::thread([&] {
#ifdef __ANDROID__
            cpu_set_t all;  // not only the caller's cores (it may be pinned)
            memset(&all, 0xff, sizeof all);
            sched_setaffinity(0, sizeof all, &all);
#endif
            work();
        });
    }
    work();
    for (auto& t : helper)
        if (t.joinable()) t.join();
}
