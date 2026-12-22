// hwcount TID SECONDS: user-mode hardware counters of one thread (perf is not needed). Build: cc -O1 -o hwcount hwcount.c
#include <linux/perf_event.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#define CACHE(c, o, r) ((c) | (o) << 8 | (r) << 16)
static const struct { const char* name; uint32_t type; uint64_t config; } kEvents[] = {
    {"cycles", PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES},
    {"instructions", PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS},
    {"branches", PERF_TYPE_HARDWARE, PERF_COUNT_HW_BRANCH_INSTRUCTIONS},
    {"branch-misses", PERF_TYPE_HARDWARE, PERF_COUNT_HW_BRANCH_MISSES},
    {"L1I-misses", PERF_TYPE_HW_CACHE, CACHE(PERF_COUNT_HW_CACHE_L1I, PERF_COUNT_HW_CACHE_OP_READ, PERF_COUNT_HW_CACHE_RESULT_MISS)},
    {"L1D-misses", PERF_TYPE_HW_CACHE, CACHE(PERF_COUNT_HW_CACHE_L1D, PERF_COUNT_HW_CACHE_OP_READ, PERF_COUNT_HW_CACHE_RESULT_MISS)},
    {"LLC-misses", PERF_TYPE_HARDWARE, PERF_COUNT_HW_CACHE_MISSES},
    {"iTLB-misses", PERF_TYPE_HW_CACHE, CACHE(PERF_COUNT_HW_CACHE_ITLB, PERF_COUNT_HW_CACHE_OP_READ, PERF_COUNT_HW_CACHE_RESULT_MISS)},
    {"dTLB-misses", PERF_TYPE_HW_CACHE, CACHE(PERF_COUNT_HW_CACHE_DTLB, PERF_COUNT_HW_CACHE_OP_READ, PERF_COUNT_HW_CACHE_RESULT_MISS)},
};
int main(int argc, char** argv) {
    enum { N = sizeof kEvents / sizeof *kEvents };
    if (argc < 3) return 2;
    int fd[N], secs = atoi(argv[2]);
    for (int i = 0; i < N; ++i) {
        struct perf_event_attr a;
        memset(&a, 0, sizeof a);
        a.size = sizeof a, a.type = kEvents[i].type, a.config = kEvents[i].config;
        a.exclude_kernel = a.exclude_hv = 1;
        a.read_format = PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING;
        fd[i] = syscall(SYS_perf_event_open, &a, atoi(argv[1]), -1, -1, 0);
        if (fd[i] < 0) perror(kEvents[i].name);
    }
    sleep(secs);
    for (int i = 0; i < N; ++i) {
        uint64_t v[3] = {0, 0, 0};
        if (fd[i] < 0 || read(fd[i], v, sizeof v) != sizeof v || !v[2]) continue;
        printf("%-14s %10.3f M/s\n", kEvents[i].name, v[0] * ((double)v[1] / v[2]) / 1e6 / secs);  // scaled for multiplexing
    }
}
