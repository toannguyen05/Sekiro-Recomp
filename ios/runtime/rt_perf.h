// Performance counters of the runtime's synchronization (framework patches 0012/0013 count, perf_ios.c reports).
// Each thread counts into its own block (no shared cache line, plain increments); the perf thread sums the blocks
// every 5 s. Only slow paths are counted: an uncontended EnterCriticalSection stays one CAS.
#pragma once
#include <stdint.h>
#include <pthread.h>
#include <time.h>

enum { RTP_OTHER, RTP_MAIN, RTP_GXWORKER, RTP_FD4JOB, RTP_EZWORK, RTP_GXRENDER, RTP_DXVK, RTP_NGROUPS };

typedef struct RtPerfT {
    // critical sections (kernel32.c): enters that found the lock held, of those acquired while spinning or after
    // parking in the kernel (and the time parked), and leaves that had to wake a parked thread
    uint64_t cs_slow, cs_spun, cs_park, cs_park_ns, cs_wake;
    // handles.c's one mutex over all kernel objects: acquisitions that found it held, and the time waited
    uint64_t hmu_contended, hmu_wait_ns;
    // WaitForSingleObject/WaitForMultipleObjects: calls, satisfied at once, polls (timeout 0) that failed, waits
    // that blocked (and their time), timeouts
    uint64_t wait_calls, wait_immediate, wait_poll_fail, wait_blocked, wait_blocked_ns, wait_timeouts;
    // SetEvent, ReleaseSemaphore, and the waiting threads they signalled
    uint64_t set_event, rel_sem, wakes;
    // SRW locks that had to wait, condition variable sleeps (and their time)
    uint64_t srw_wait, srw_wait_ns, cv_sleep, cv_sleep_ns;
    // Sleep(0), Sleep(n > 0) (and the time asked), SwitchToThread, and its naps (a wait loop: kernel32.c)
    uint64_t sleep0, sleepn, sleepn_ns, yields, naps;
    // waits satisfied by h_wait's lock-free fast path (0014), a part of wait_immediate
    uint64_t wait_fast;
    int group;   // RTP_*: from the thread's name (rt_perf_name)
} RtPerfT;

extern __thread RtPerfT *rt_perf_t;
RtPerfT *rt_perf_new(void);
static inline __attribute__((always_inline)) RtPerfT *rt_perf_tls(void) { RtPerfT *p = rt_perf_t; return p ? p : rt_perf_new(); }
static inline __attribute__((always_inline)) uint64_t rt_now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
void rt_perf_name(const char *name);   // the calling thread's name (its group)

// perf_ios.c
void rt_frame_presented(void);   // vk_ios.c, at each present
void rt_perf_report(void);       // the perf thread, every 5 s
