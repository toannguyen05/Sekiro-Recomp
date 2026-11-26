// Benchmark measurements, every 5 s into the log (the perf thread of boot_ios.m calls rt_perf_report):
//   [fps]   frame rate with the frame time percentiles (p50/p95/p99), the 1% low and the hitches
//   [ft]    every frame time of the window, in 0.1 ms (SEKIRO_BENCH=1; ios/tools/bench/analyze_log.py reads them)
//   [cpu]   CPU time per frame of each thread group, exact (thread_info user + system time, not the decayed
//           cpu_usage of the [perf] line)
//   [power] the process's instructions, cycles and energy per frame, the share on performance cores, CPU time per
//           QoS class and wakeups (proc_pid_rusage, RUSAGE_INFO_V6): what a change costs, whatever clocks iOS chose
//   [sync]  the runtime's synchronization: contended critical sections, the handle mutex, waits, wakes, SRW locks,
//           condition variables, Sleep and SwitchToThread, per thread group, with the time blocked per frame
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <sys/resource.h>
#include <dispatch/dispatch.h>
#include "rt.h"
#include "rt_perf.h"

int proc_pid_rusage(int pid, int flavor, rusage_info_t *buffer);   // libproc.h, not in the iOS SDK

// ---------------- per-thread counter blocks ----------------
__thread RtPerfT *rt_perf_t;
#define PF_MAX 1024
static _Atomic(RtPerfT *) pf_all[PF_MAX];
static _Atomic int pf_n;
static RtPerfT pf_overflow;   // threads past PF_MAX share it (approximate counts)
static int group_of(const char *n) {
    if (!n || !*n) return RTP_OTHER;
    if (!strcmp(n, "game main")) return RTP_MAIN;
    if (!strncmp(n, "GXWorker", 8)) return RTP_GXWORKER;
    if (!strncmp(n, "FD4JobWorker", 12)) return RTP_FD4JOB;
    if (!strncmp(n, "EzWorkPool", 10)) return RTP_EZWORK;
    if (!strcmp(n, "GXRenderThread")) return RTP_GXRENDER;
    if (!strncmp(n, "dxvk-", 5)) return RTP_DXVK;
    return RTP_OTHER;
}
static const char *const group_name[RTP_NGROUPS] = { "other", "main", "GXWorker", "FD4JobWorker", "EzWorkPool", "GXRenderThread", "dxvk" };
RtPerfT *rt_perf_new(void) {
    int i = atomic_fetch_add(&pf_n, 1);
    RtPerfT *p = i < PF_MAX ? calloc(1, sizeof *p) : NULL;
    if (!p) { rt_perf_t = &pf_overflow; return &pf_overflow; }
    char name[64] = ""; pthread_getname_np(pthread_self(), name, sizeof name);
    p->group = group_of(name);
    rt_perf_t = p;
    atomic_store_explicit(&pf_all[i], p, memory_order_release);
    return p;
}
void rt_perf_name(const char *name) { rt_perf_tls()->group = group_of(name); }

static double g_tb;   // ns per mach tick
static uint64_t g_t0;   // the t= of the lines: seconds since the app started
__attribute__((constructor)) static void perf_init(void) {
    mach_timebase_info_data_t tb; mach_timebase_info(&tb);
    g_tb = (double)tb.numer / tb.denom; g_t0 = rt_now_ns();
}
static double tnow(void) { return (rt_now_ns() - g_t0) / 1e9; }

// ---------------- frames ----------------
static _Atomic uint64_t g_frames;
#define FT_MAX 8192
static uint32_t ft[FT_MAX], fs[FT_MAX];   // frame intervals of the window in microseconds (present thread only)
static int ft_n, bench = -1;
static uint64_t fw_t0, fw_last;
static int cmp_u32(const void *a, const void *b) { uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }
static void fps_window(uint64_t now) {
    int n = ft_n;
    if (n < 1) return;
    memcpy(fs, ft, (size_t)n * sizeof *fs);
    qsort(fs, (size_t)n, sizeof *fs, cmp_u32);
    double span = (double)(now - fw_t0);
    int k1 = n / 100 > 0 ? n / 100 : 1, h25 = 0, h50 = 0;
    double low = 0;
    for (int i = n - k1; i < n; i++) low += fs[i];
    for (int i = 0; i < n; i++) { h25 += fs[i] > 25000; h50 += fs[i] > 50000; }
    rt_log("[fps] %.1f fps, avg %.2f ms, worst %.2f ms | p50 %.2f p95 %.2f p99 %.2f ms, 1%% low %.1f fps, >25ms %d >50ms %d"
           " | t=%.1f\n",
           n * 1e9 / span, span / 1e6 / n, fs[n - 1] / 1e3, fs[n / 2] / 1e3, fs[n * 95 / 100] / 1e3, fs[n * 99 / 100] / 1e3,
           1e6 / (low / k1), h25, h50, tnow());
    if (bench) {
        char line[1100]; int o = 0;
        for (int i = 0; i < n; i++) {
            if (!o) o = snprintf(line, sizeof line, "[ft] t=%.2f", tnow());
            o += snprintf(line + o, sizeof line - (size_t)o, " %u", (ft[i] + 50) / 100);
            if (o > 1000 || i == n - 1) { rt_log("%s\n", line); o = 0; }
        }
    }
}
void rt_frame_presented(void) {
    uint64_t now = rt_now_ns();
    atomic_fetch_add_explicit(&g_frames, 1, memory_order_relaxed);
    if (bench < 0) { const char *b = getenv("SEKIRO_BENCH"); bench = b && atoi(b); }
    if (!fw_t0) { fw_t0 = fw_last = now; return; }
    uint64_t d = (now - fw_last) / 1000;
    fw_last = now;
    if (ft_n < FT_MAX) ft[ft_n++] = d > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)d;
    if (now - fw_t0 >= 5000000000ull) { fps_window(now); fw_t0 = now; ft_n = 0; }
}

// ---------------- CPU time per thread group ----------------
enum { CG_MAIN, CG_CS, CG_DXVKQ, CG_GXW, CG_FD4, CG_EZW, CG_GXR, CG_GUEST, CG_METAL, CG_UI, CG_TOOLS, CG_OTHER, CG_N };
static const char *const cg_name[CG_N] = { "main", "dxvk-cs", "dxvk-other", "GXWorker", "FD4JobWorker", "EzWorkPool",
                                           "GXRenderThread", "game-other", "metal/system", "ui-main", "tools", "other" };
static int cpu_group(const char *n) {
    if (!strcmp(n, "game main")) return CG_MAIN;
    if (!strcmp(n, "dxvk-cs")) return CG_CS;
    if (!strncmp(n, "dxvk-", 5)) return CG_DXVKQ;
    if (!strncmp(n, "GXWorker", 8)) return CG_GXW;
    if (!strncmp(n, "FD4JobWorker", 12)) return CG_FD4;
    if (!strncmp(n, "EzWorkPool", 10)) return CG_EZW;
    if (!strcmp(n, "GXRenderThread")) return CG_GXR;
    if (!strcmp(n, "ui-main")) return CG_UI;
    if (!strcmp(n, "perf monitor") || !strcmp(n, "sampler")) return CG_TOOLS;
    if (!strncmp(n, "q:", 2) || !strcmp(n, "?")) return CG_METAL;
    return CG_GUEST;   // the game's other threads (named, or g<guest thread id> by framework patch 0009)
}
#define TC_MAX 4096
static struct { uint64_t id, ns; } tc[TC_MAX];
static int tc_ready;
extern mach_port_t rt_ui_main_port;   // boot_ios.m
static void cpu_window(double frames, double secs) {
    thread_act_array_t th; mach_msg_type_number_t n = 0;
    if (task_threads(mach_task_self(), &th, &n)) return;
    double g[CG_N] = {0}; int cnt[CG_N] = {0};
    for (mach_msg_type_number_t i = 0; i < n; i++) {
        thread_basic_info_data_t bi; mach_msg_type_number_t c = THREAD_BASIC_INFO_COUNT;
        thread_identifier_info_data_t ii; mach_msg_type_number_t c2 = THREAD_IDENTIFIER_INFO_COUNT;
        if (thread_info(th[i], THREAD_BASIC_INFO, (thread_info_t)&bi, &c) ||
            thread_info(th[i], THREAD_IDENTIFIER_INFO, (thread_info_t)&ii, &c2)) continue;
        uint64_t ns = ((uint64_t)bi.user_time.seconds + (uint64_t)bi.system_time.seconds) * 1000000000ull
                    + ((uint64_t)bi.user_time.microseconds + (uint64_t)bi.system_time.microseconds) * 1000ull;
        uint64_t h = (ii.thread_id * 0x9E3779B97F4A7C15ull) >> 52, d = 0;
        for (int k = 0; k < 64; k++) {
            int s = (int)((h + (uint64_t)k) & (TC_MAX - 1));
            if (tc[s].id == ii.thread_id) { d = ns - tc[s].ns; tc[s].ns = ns; break; }
            if (!tc[s].id) { tc[s].id = ii.thread_id; tc[s].ns = ns; d = tc_ready ? ns : 0; break; }   // new thread: all its time
        }
        char name[64] = "";
        pthread_t pt = pthread_from_mach_thread_np(th[i]);
        if (th[i] == rt_ui_main_port) snprintf(name, sizeof name, "ui-main");
        else if (pt) pthread_getname_np(pt, name, sizeof name);
        if (!name[0] && ii.dispatch_qaddr) {
            void *qp = *(void **)(uintptr_t)ii.dispatch_qaddr;
            const char *l = qp ? dispatch_queue_get_label((dispatch_queue_t)qp) : NULL;
            if (l && *l) snprintf(name, sizeof name, "q:%s", l);
        }
        if (!name[0]) snprintf(name, sizeof name, "?");
        int k = cpu_group(name);
        g[k] += (double)d; if (d) cnt[k]++;
    }
    for (mach_msg_type_number_t i = 0; i < n; i++) mach_port_deallocate(mach_task_self(), th[i]);
    vm_deallocate(mach_task_self(), (vm_address_t)th, n * sizeof *th);
    if (!tc_ready) { tc_ready = 1; return; }
    double div = frames > 0 ? frames : 1, tot = 0;
    char line[1024]; int o = snprintf(line, sizeof line, "[cpu] t=%.1f frames %.0f (%.1f/s) %s:", tnow(), frames, frames / secs,
                                      frames > 0 ? "ms/frame" : "ms/window");
    for (int k = 0; k < CG_N; k++) {
        tot += g[k];
        if (g[k] / 1e6 / div >= 0.005)
            o += snprintf(line + o, sizeof line - (size_t)o, cnt[k] > 1 ? " %s %.2f(%d)" : " %s %.2f", cg_name[k], g[k] / 1e6 / div, cnt[k]);
    }
    rt_log("%s | total %.2f = %.2f cores\n", line, tot / 1e6 / div, tot / 1e9 / secs);
}

// ---------------- process counters (instructions, cycles, energy) ----------------
static struct rusage_info_v6 ru_prev;
static int ru_state;   // 0 first call, 1 working, -1 unavailable
static void power_window(double frames, double secs) {
    struct rusage_info_v6 r;
    if (ru_state < 0) return;
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V6, (rusage_info_t *)&r)) {
        if (ru_state == 0) rt_log("[power] proc_pid_rusage unavailable\n");
        ru_state = -1; return;
    }
    if (ru_state == 0) { ru_prev = r; ru_state = 1; return; }
    struct rusage_info_v6 p = ru_prev; ru_prev = r;
    double div = frames > 0 ? frames : 1;
#define D(f) ((double)(r.f - p.f))
    double ins = D(ri_instructions), cyc = D(ri_cycles), e = D(ri_energy_nj), pe = D(ri_penergy_nj);
    double cpu = (D(ri_user_time) + D(ri_system_time)) * g_tb, pcpu = (D(ri_user_ptime) + D(ri_system_ptime)) * g_tb;
    rt_log("[power] t=%.1f %s: %.1fM instr (P %.0f%%), %.1fM cycles (P %.0f%%), IPC %.2f | energy %.2f mJ (P %.0f%%) = %.2f W"
           " | cpu %.2f ms (P-cores %.0f%%), runnable %.2f ms | wakeups %.0f/s (idle %.0f/s) | qos ms: UI %.2f IN %.2f DEF %.2f UT %.2f BG %.2f"
           " | footprint %.0f MB\n",
           tnow(), frames > 0 ? "per frame" : "per window",
           ins / 1e6 / div, ins > 0 ? 100 * D(ri_pinstructions) / ins : 0, cyc / 1e6 / div, cyc > 0 ? 100 * D(ri_pcycles) / cyc : 0,
           cyc > 0 ? ins / cyc : 0, e / 1e6 / div, e > 0 ? 100 * pe / e : 0, e / 1e9 / secs,
           cpu / 1e6 / div, cpu > 0 ? 100 * pcpu / cpu : 0, D(ri_runnable_time) * g_tb / 1e6 / div,
           D(ri_interrupt_wkups) / secs, D(ri_pkg_idle_wkups) / secs,
           D(ri_cpu_time_qos_user_interactive) * g_tb / 1e6 / div, D(ri_cpu_time_qos_user_initiated) * g_tb / 1e6 / div,
           D(ri_cpu_time_qos_default) * g_tb / 1e6 / div, D(ri_cpu_time_qos_utility) * g_tb / 1e6 / div,
           D(ri_cpu_time_qos_background) * g_tb / 1e6 / div, r.ri_phys_footprint / 1048576.0);
#undef D
}

// ---------------- synchronization ----------------
static RtPerfT sy_prev[RTP_NGROUPS];
static int sy_ready;
static void sync_window(double frames, double secs) {
    RtPerfT cur[RTP_NGROUPS]; memset(cur, 0, sizeof cur);
    int n = atomic_load(&pf_n); if (n > PF_MAX) n = PF_MAX;
    for (int i = 0; i <= n; i++) {
        RtPerfT *p = i < n ? atomic_load_explicit(&pf_all[i], memory_order_acquire) : &pf_overflow;
        if (!p) continue;
        RtPerfT *g = &cur[p->group >= 0 && p->group < RTP_NGROUPS ? p->group : RTP_OTHER];
        uint64_t *d = (uint64_t *)g; const uint64_t *s = (const uint64_t *)p;
        for (size_t k = 0; k < offsetof(RtPerfT, group) / sizeof(uint64_t); k++) d[k] += s[k];
    }
    if (!sy_ready) { memcpy(sy_prev, cur, sizeof cur); sy_ready = 1; return; }
    RtPerfT d[RTP_NGROUPS], all; memset(&all, 0, sizeof all);
    for (int k = 0; k < RTP_NGROUPS; k++) {
        uint64_t *x = (uint64_t *)&d[k]; const uint64_t *a = (const uint64_t *)&cur[k], *b = (const uint64_t *)&sy_prev[k];
        uint64_t *t = (uint64_t *)&all;
        for (size_t j = 0; j < offsetof(RtPerfT, group) / sizeof(uint64_t); j++) { x[j] = a[j] - b[j]; t[j] += x[j]; }
    }
    memcpy(sy_prev, cur, sizeof cur);
    double div = frames > 0 ? frames : 1;
#define PS(f) ((double)all.f / secs)
#define MS(f) ((double)all.f / 1e6 / secs)
    rt_log("[sync] t=%.1f per second: cs slow %.0f (spun %.0f, parked %.0f for %.2f ms) wakes %.0f | handle mutex contended %.0f"
           " (%.2f ms) | waits %.0f (at once %.0f, lock-free %.0f, failed polls %.0f, blocked %.0f for %.1f ms, timeouts %.0f) | SetEvent %.0f"
           " ReleaseSemaphore %.0f, threads woken %.0f | SRW waits %.0f (%.2f ms), CV sleeps %.0f (%.1f ms) | Sleep(0) %.0f"
           " Sleep(n) %.0f (%.0f ms), SwitchToThread %.0f (naps %.0f)\n",
           tnow(), PS(cs_slow), PS(cs_spun), PS(cs_park), MS(cs_park_ns), PS(cs_wake), PS(hmu_contended), MS(hmu_wait_ns),
           PS(wait_calls), PS(wait_immediate), PS(wait_fast), PS(wait_poll_fail), PS(wait_blocked), MS(wait_blocked_ns), PS(wait_timeouts),
           PS(set_event), PS(rel_sem), PS(wakes), PS(srw_wait), MS(srw_wait_ns), PS(cv_sleep), MS(cv_sleep_ns),
           PS(sleep0), PS(sleepn), MS(sleepn_ns), PS(yields), PS(naps));
#undef PS
#undef MS
    // per group: what its threads did per frame, and the time they spent blocked in each kind of wait
    char line[1400]; int o = snprintf(line, sizeof line, "[sync] t=%.1f %s:", tnow(), frames > 0 ? "per frame" : "per window");
    for (int k = 0; k < RTP_NGROUPS; k++) {
        RtPerfT *x = &d[k];
        if (!x->wait_calls && !x->cs_slow && !x->srw_wait && !x->cv_sleep && !x->sleep0 && !x->sleepn && !x->yields) continue;
        o += snprintf(line + o, sizeof line - (size_t)o,
                      " %s{waits %.1f blocked %.2f ms, polls %.1f | cs %.1f parked %.2f ms | mutex %.2f ms | srw %.2f ms cv %.2f ms"
                      " | sleep0 %.1f sleepN %.2f ms yield %.1f}",
                      group_name[k], x->wait_calls / div, x->wait_blocked_ns / 1e6 / div, x->wait_poll_fail / div,
                      x->cs_slow / div, x->cs_park_ns / 1e6 / div, x->hmu_wait_ns / 1e6 / div, x->srw_wait_ns / 1e6 / div,
                      x->cv_sleep_ns / 1e6 / div, x->sleep0 / div, x->sleepn_ns / 1e6 / div, x->yields / div);
        if (o > 1300) break;
    }
    rt_log("%s\n", line);
}

// ---------------- what x86 ordering costs on this CPU (once, at the first report) ----------------
// The translated code keeps x86's order with an acquire load (LDAPR) per guest load and a release store (STLR) per
// store (framework/runtime/cpu.h). The same struct-update loop (4 loads, 2 stores per 32-byte element, 64 KB: L1/L2)
// timed with those, with acquire loads and plain stores, and with relaxed accesses, on a performance core
// (user-interactive QoS) and an efficiency core (background QoS). On an M1 Pro: 2.9 / 2.8 / 0.8 ns per element, the
// acquire loads being the cost.
#define TSO_LD(name, ord) static inline __attribute__((always_inline)) uint32_t name(uint64_t a) { return __atomic_load_n((uint32_t *)(uintptr_t)a, ord); }
#define TSO_ST(name, ord) static inline __attribute__((always_inline)) void name(uint64_t a, uint32_t v) { __atomic_store_n((uint32_t *)(uintptr_t)a, v, ord); }
TSO_LD(tso_la, __ATOMIC_ACQUIRE) TSO_LD(tso_lr, __ATOMIC_RELAXED) TSO_ST(tso_sr, __ATOMIC_RELEASE) TSO_ST(tso_sx, __ATOMIC_RELAXED)
#define TSO_KERNEL(NAME, LDF, STF) __attribute__((noinline)) static uint64_t NAME(uint64_t base, size_t n, int reps) { \
    uint64_t acc = 0; \
    for (int r = 0; r < reps; r++) for (size_t i = 0; i < n; i++) { \
        uint64_t p = base + i * 32; \
        uint32_t x = LDF(p), y = LDF(p + 4), f = LDF(p + 8), g = LDF(p + 20); \
        uint32_t s = x + y * 3u; if (f & 1) s ^= g; \
        STF(p + 12, s); STF(p + 16, x ^ (y >> 3)); acc += s; \
    } return acc; }
TSO_KERNEL(tso_k_aa, tso_la, tso_sr) TSO_KERNEL(tso_k_ax, tso_la, tso_sx) TSO_KERNEL(tso_k_rr, tso_lr, tso_sx)
static void tso_probe(void) {
    size_t bytes = 64 << 10, n = bytes / 32; int reps = 64;
    uint8_t *buf = aligned_alloc(64, bytes); if (!buf) return;
    for (size_t i = 0; i < bytes; i++) buf[i] = (uint8_t)(i * 37);
    uint64_t (*const ks[3])(uint64_t, size_t, int) = { tso_k_aa, tso_k_ax, tso_k_rr };
    double ns[2][3]; size_t cpu[2] = {0};
    for (int q = 0; q < 2; q++) {
        pthread_set_qos_class_self_np(q ? QOS_CLASS_BACKGROUND : QOS_CLASS_USER_INTERACTIVE, 0);
        for (int k = 0; k < 3; k++) {
            double best = 1e9; uint64_t sink = 0;
            for (int t = 0; t < 5; t++) {
                uint64_t t0 = rt_now_ns(); sink += ks[k]((uint64_t)(uintptr_t)buf, n, reps);
                double dt = (double)(rt_now_ns() - t0); if (dt < best) best = dt;
            }
            __asm__ volatile("" : : "r"(sink));
            ns[q][k] = best / ((double)n * reps);
        }
        pthread_cpu_number_np(&cpu[q]);
    }
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    free(buf);
    rt_log("[tso] ns per element (4 loads + 2 stores): P-core (cpu %zu) TSO %.2f, acquire loads only %.2f, relaxed %.2f;"
           " E-core (cpu %zu) TSO %.2f, acquire loads only %.2f, relaxed %.2f\n",
           cpu[0], ns[0][0], ns[0][1], ns[0][2], cpu[1], ns[1][0], ns[1][1], ns[1][2]);
}

// ---------------- where contention comes from ([hot] lines, every 15 s) ----------------
// Sampled call sites (framework patch 0015): contended critical sections by (lock, guest return address) with the
// group of the thread holding the lock, waits and the main thread's Sleep(0) by guest return address. The guest
// addresses are those of the original executable (look them up there: REA/Ghidra), with the translated function
// that contains them.
#define HOT_SLOTS 4096
typedef struct { _Atomic uint64_t key, a, b, c, n; _Atomic uint64_t g[RTP_NGROUPS]; } HotSlot;
static HotSlot hot_cs[HOT_SLOTS], hot_wait[HOT_SLOTS], hot_sleep[HOT_SLOTS];
static _Atomic uint8_t tid_group[16384];   // guest thread id / 4 -> RTP_* + 1 (0 unknown)
static void hot_add(HotSlot *t, uint64_t a, uint64_t b, uint64_t c, int g) {
    uint64_t key = (a * 0x9E3779B97F4A7C15ull) ^ (b + 0x632BE59BD9B4E019ull) ^ (b << 21) ^ (c * 0xD6E8FEB86659FD93ull);
    if (!key) key = 1;
    for (uint64_t i = 0, h = key >> 52; i < 32; i++) {
        HotSlot *s = &t[(h + i) & (HOT_SLOTS - 1)];
        uint64_t k = atomic_load_explicit(&s->key, memory_order_relaxed);
        if (!k) {
            uint64_t z = 0;
            if (atomic_compare_exchange_strong(&s->key, &z, key)) { atomic_store(&s->a, a); atomic_store(&s->b, b); atomic_store(&s->c, c); k = key; }
            else k = z;
        }
        if (k == key) {
            atomic_fetch_add_explicit(&s->n, 1, memory_order_relaxed);
            if (g >= 0 && g < RTP_NGROUPS) atomic_fetch_add_explicit(&s->g[g], 1, memory_order_relaxed);
            return;
        }
    }
}
// the return address at the guest rsp, and the next value up the guest stack (16 slots) inside the image's .text
static void guest_callers(uint64_t rsp, uint64_t *r1, uint64_t *r2) {
    extern uint64_t rt_fast_lo, rt_fast_n;
    uint64_t lo = rt_fast_lo, hi = rt_fast_lo + rt_fast_n * 16;
    *r1 = rsp ? *(const uint64_t *)(uintptr_t)rsp : 0; *r2 = 0;
    for (int k = 1; rsp && k <= 16; k++) {
        uint64_t v = *(const uint64_t *)(uintptr_t)(rsp + 8u * (unsigned)k);
        if (v >= lo && v < hi) { *r2 = v; break; }
    }
}
void rt_hot_cs(uint64_t lock, uint64_t rsp, uint32_t self, uint32_t owner) {
    RtPerfT *pf = rt_perf_tls();
    if (pf->gtid != self) pf->gtid = self;
    atomic_store_explicit(&tid_group[(self / 4) & 16383], (uint8_t)(pf->group + 1), memory_order_relaxed);
    if (++pf->hot_tick & 15) return;
    int og = atomic_load_explicit(&tid_group[(owner / 4) & 16383], memory_order_relaxed);
    uint64_t r1, r2; guest_callers(rsp, &r1, &r2);
    hot_add(hot_cs, lock, r1, r2, og ? og - 1 : RTP_OTHER);
}
void rt_hot_wait(uint64_t rsp, int kind) { uint64_t r1, r2; guest_callers(rsp, &r1, &r2); hot_add(hot_wait, r1, r2, 0, kind); }
void rt_hot_sleep0(uint64_t rsp) {
    RtPerfT *pf = rt_perf_tls();
    if (pf->group != RTP_MAIN || (++pf->hot_tick_sleep & 3)) return;
    uint64_t r1, r2; guest_callers(rsp, &r1, &r2); hot_add(hot_sleep, r1, r2, 0, -1);
}
// the translated function containing a guest address (gfuncs is sorted by address), as "F_<addr>+0x<off>"
static void guest_fn(uint64_t a, char *out, size_t n) {
    int lo = 0, hi = ngfuncs - 1, k = -1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (gfuncs[m].addr <= a) { k = m; lo = m + 1; } else hi = m - 1; }
    if (k < 0) snprintf(out, n, "?");
    else snprintf(out, n, "F_%llx+0x%llx", (unsigned long long)gfuncs[k].addr, (unsigned long long)(a - gfuncs[k].addr));
}
typedef struct { uint64_t a, b, c, n, g[RTP_NGROUPS]; } HotRow;
static int hot_cmp(const void *x, const void *y) { const HotRow *p = x, *q = y; return q->n > p->n ? 1 : q->n < p->n ? -1 : 0; }
static int hot_take(HotSlot *t, HotRow *rows) {
    int m = 0;
    for (int i = 0; i < HOT_SLOTS; i++) {
        uint64_t n = atomic_exchange_explicit(&t[i].n, 0, memory_order_relaxed);
        HotRow r = { atomic_load(&t[i].a), atomic_load(&t[i].b), atomic_load(&t[i].c), n, {0} };
        for (int g = 0; g < RTP_NGROUPS; g++) r.g[g] = atomic_exchange_explicit(&t[i].g[g], 0, memory_order_relaxed);
        if (n) rows[m++] = r;
    }
    qsort(rows, (size_t)m, sizeof *rows, hot_cmp);
    return m;
}
static void hot_report(double secs) {
    static HotRow rows[HOT_SLOTS];
    static const char *const kinds[4] = { "manual-reset event", "auto-reset event", "semaphore", "other" };
    char fn[64], fn2[64], line[2400];
    int m = hot_take(hot_cs, rows), o = snprintf(line, sizeof line, "[hot] t=%.1f contended critical sections /s (lock @ guest caller <- its caller, held by):", tnow());
    for (int i = 0; i < m && i < 10 && o < 2200; i++) {
        guest_fn(rows[i].b, fn, sizeof fn); guest_fn(rows[i].c, fn2, sizeof fn2);
        o += snprintf(line + o, sizeof line - (size_t)o, " | %llx @ %llx (%s) <- %llx (%s) %.0f", (unsigned long long)rows[i].a,
                      (unsigned long long)rows[i].b, fn, (unsigned long long)rows[i].c, fn2, 16.0 * rows[i].n / secs);
        uint64_t best = 0; int bg = -1; for (int g = 0; g < RTP_NGROUPS; g++) if (rows[i].g[g] > best) { best = rows[i].g[g]; bg = g; }
        if (bg >= 0) o += snprintf(line + o, sizeof line - (size_t)o, " by %s %.0f%%", group_name[bg], 100.0 * best / rows[i].n);
    }
    rt_log("%s\n", line);
    m = hot_take(hot_wait, rows); o = snprintf(line, sizeof line, "[hot] t=%.1f waits /s (guest caller <- its caller, objects):", tnow());
    for (int i = 0; i < m && i < 10 && o < 2200; i++) {
        guest_fn(rows[i].a, fn, sizeof fn); guest_fn(rows[i].b, fn2, sizeof fn2);
        uint64_t best = 0; int bk = 3; for (int g = 0; g < 4; g++) if (rows[i].g[g] > best) { best = rows[i].g[g]; bk = g; }
        o += snprintf(line + o, sizeof line - (size_t)o, " | %llx (%s) <- %llx (%s) %.0f %s", (unsigned long long)rows[i].a, fn,
                      (unsigned long long)rows[i].b, fn2, 64.0 * rows[i].n / secs, kinds[bk]);
    }
    rt_log("%s\n", line);
    m = hot_take(hot_sleep, rows); o = snprintf(line, sizeof line, "[hot] t=%.1f main thread Sleep(0) /s (guest caller <- its caller):", tnow());
    for (int i = 0; i < m && i < 8 && o < 2200; i++) {
        guest_fn(rows[i].a, fn, sizeof fn); guest_fn(rows[i].b, fn2, sizeof fn2);
        o += snprintf(line + o, sizeof line - (size_t)o, " | %llx (%s) <- %llx (%s) %.0f", (unsigned long long)rows[i].a, fn,
                      (unsigned long long)rows[i].b, fn2, 4.0 * rows[i].n / secs);
    }
    rt_log("%s\n", line);
}

// PGO=gen builds (build-ipa.sh): the instrumented code's counters are written to Documents/Sekiro.profraw every 60 s
// (an iOS app is ended, not exited: the profile runtime's write at exit never runs). Each write holds everything since
// the launch.
#ifdef RT_PGO_GEN
int __llvm_profile_write_file(void);
void __llvm_profile_set_filename(const char *);
static void pgo_flush(int reports) {
    static char path[1024];
    if (!path[0]) {
        const char *h = getenv("HOME");
        snprintf(path, sizeof path, "%s/Documents/Sekiro.profraw", h ? h : ".");
        __llvm_profile_set_filename(path);
        rt_log("[pgo] instrumented build: profile written to %s every 60 s\n", path);
    }
    if (reports % 12) return;
    uint64_t t0 = rt_now_ns(); int r = __llvm_profile_write_file();
    rt_log("[pgo] t=%.1f profile written (%d) in %.0f ms\n", tnow(), r, (rt_now_ns() - t0) / 1e6);
}
#endif

static uint64_t rp_frames, rp_ns;
void rt_perf_report(void) {
    static int reports; static uint64_t hot_ns;
#ifdef RT_PGO_GEN
    pgo_flush(reports + 1);
#endif
    if (++reports % 3 == 0) { uint64_t t = rt_now_ns(); hot_report(hot_ns ? (t - hot_ns) / 1e9 : 15.0); hot_ns = t; }
    static int tso_done; if (!tso_done) { tso_done = 1; tso_probe(); }
    uint64_t now = rt_now_ns(), fr = atomic_load(&g_frames);
    double secs = rp_ns ? (now - rp_ns) / 1e9 : 5.0, frames = (double)(fr - rp_frames);
    if (!rp_ns) frames = 0;
    rp_frames = fr; rp_ns = now;
    cpu_window(frames, secs);
    power_window(frames, secs);
    sync_window(frames, secs);
}
