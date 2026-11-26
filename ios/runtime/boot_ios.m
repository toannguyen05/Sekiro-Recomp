// iOS entry point, replacing boot.c: UIApplicationMain on the main thread, the guest on its own thread.
//
// Game files: <app Documents>/<rt_game.steam_folder>/ (must contain rt_game.exe). Documents is visible in the Files
// app and to `devicectl device copy`; <env_prefix>_GAME_DIR overrides it. The image is rt_game.image from the app
// bundle when there is one (a DRM-free copy of the exe, made at build time), else <game folder>/<rt_game.exe>.
// From the DOOM iOS port (DOOM-Recomp PR #4), made game-agnostic.
#import <UIKit/UIKit.h>
#import <AVFAudio/AVFAudio.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "rt.h"
#include "rt_perf.h"
#include "cocoa.h"
#include "game.h"

void win32_init(int argc, char **argv);
int rt_guest_strip_claimed(void);              // rt.c (ios/patches/framework/0001-ios-claim-guest-strip.patch)
UIViewController *cocoa_ios_root(void);
void cocoa_ios_start(void);

// The game restarts itself through CreateProcess to switch renderer or mode; an iOS app cannot start another
// copy of itself.
int rt_relaunch(int nargs, char **args) {
    (void)args;
    rt_log("[boot] relaunch requested (%d game args): not possible on iOS\n", nargs);
    return 0;
}

static char g_exe[PATH_MAX], g_dir[PATH_MAX];
static int g_argc; static char **g_argv;

static NSString *log_path(NSString *docs) { return [docs stringByAppendingPathComponent:[NSString stringWithFormat:@"%s.log", rt_game.log_name]]; }
// the logs of the last 5 launches: <name>.log (this one), <name>.1.log (the one before) ... <name>.4.log, so that
// several benchmark runs can be made in a row and pulled together (ios/windows/device-log.sh)
static void rotate_logs(NSString *docs) {
    for (int i = 4; i >= 1; i--) {
        NSString *from = i == 1 ? log_path(docs)
            : [docs stringByAppendingPathComponent:[NSString stringWithFormat:@"%s.%d.log", rt_game.log_name, i - 1]];
        NSString *to = [docs stringByAppendingPathComponent:[NSString stringWithFormat:@"%s.%d.log", rt_game.log_name, i]];
        rename(from.fileSystemRepresentation, to.fileSystemRepresentation);
    }
}

// SizeOfImage from a PE file's optional header, or 0
static uint64_t pe_image_size(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return 0;
    uint8_t h[0x400] = {0}; size_t n = fread(h, 1, sizeof h, f); fclose(f);
    if (n < 0x40 || h[0] != 'M' || h[1] != 'Z') return 0;
    uint32_t pe = *(uint32_t *)(h + 0x3c);
    if (pe + 24 + 60 > n || memcmp(h + pe, "PE\0\0", 4)) return 0;
    return *(uint32_t *)(h + pe + 24 + 56);
}

static pthread_t g_game_main_pt;   // the game's main thread (rt_qpc_hook below)

// Frame work interval (SEKIRO_WORKGROUP=1): the game's main thread, and the threads named in SEKIRO_WORKGROUP_THREADS
// (default dxvk-cs and GXRenderThread) when they name themselves, join a work interval (os_workgroup, made with
// AudioWorkIntervalCreate) whose interval the main thread opens at each frame with a 16.7 ms deadline. Apple's
// performance controller is told the work has a deadline every frame, which is what keeps real-time audio threads on
// fast cores and clocks; without it the game's threads are just busy threads to it.
#import <AudioToolbox/AudioWorkInterval.h>
#include <mach/mach_time.h>
#include <os/workgroup.h>
static os_workgroup_interval_t g_wg;
static double g_mach_per_ms;
static int g_rt;   // SEKIRO_RT=1
static void wg_join_self(const char *who) {
    rt_log("[perf] %s joining the frame work interval\n", who);
    os_workgroup_join_token_t tok = calloc(1, sizeof *tok);   // kept: the thread never leaves
    int r = tok ? os_workgroup_join(g_wg, tok) : ENOMEM;
    rt_log("[perf] %s joined the frame work interval: %s\n", who, r ? strerror(r) : "ok");
}
// SEKIRO_RT=1: the thread becomes a real-time (time constraint) thread with a 16.7 ms period and SEKIRO_RT_COMPUTE_MS
// (default 10) of work per period: what Apple's scheduler keeps on time, like audio threads. Only real-time threads
// may join a work interval (Apple: "Only real-time threads can join an audio workgroup").
#include <mach/thread_policy.h>
static int set_realtime(const char *who) {
    const char *c = getenv("SEKIRO_RT_COMPUTE_MS");
    double period = 1000.0 / 60, compute = c && atof(c) > 0 ? atof(c) : 10;
    if (compute > period) compute = period;
    thread_time_constraint_policy_data_t p = {
        .period = (uint32_t)(period * g_mach_per_ms),
        .computation = (uint32_t)(compute * g_mach_per_ms),
        .constraint = (uint32_t)(period * g_mach_per_ms),
        .preemptible = 1,
    };
    mach_port_t self = mach_thread_self();
    kern_return_t kr = thread_policy_set(self, THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&p,
                                         THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    mach_port_deallocate(mach_task_self(), self);
    rt_log("[perf] %s real-time (period %.1f ms, computation %.1f ms): %s\n", who, period, compute,
           kr ? mach_error_string(kr) : "ok");
    return kr == KERN_SUCCESS;
}
static int name_listed(const char *name, const char *env, const char *dflt) {
    const char *list = getenv(env);
    if (!list) list = dflt;
    size_t n = strlen(name);
    for (const char *p = list; *p; ) {
        const char *e = strchr(p, ','); size_t k = e ? (size_t)(e - p) : strlen(p);
        if (k == n && !strncmp(p, name, n)) return 1;
        if (!e) break;
        p = e + 1;
    }
    return 0;
}
// SEKIRO_LOW_QOS: comma-separated name prefixes (e.g. GXWorker,FD4JobWorker): those threads drop from the user-initiated
// QoS every game thread starts with (framework patch 0009) to SEKIRO_LOW_QOS_CLASS (utility by default), which Apple's
// scheduler runs on the efficiency cores at their efficient clocks. The power budget the CPU shares with the GPU then
// goes to the threads each frame waits for (the main thread, dxvk-cs), not to workers that are idle most of the time.
static int prefix_listed(const char *name, const char *list) {
    for (const char *p = list; p && *p; ) {
        const char *e = strchr(p, ','); size_t k = e ? (size_t)(e - p) : strlen(p);
        if (k && !strncmp(name, p, k)) return 1;
        if (!e) break;
        p = e + 1;
    }
    return 0;
}
static void low_qos(const char *name) {
    if (!prefix_listed(name, getenv("SEKIRO_LOW_QOS"))) return;
    const char *c = getenv("SEKIRO_LOW_QOS_CLASS");
    qos_class_t q = QOS_CLASS_UTILITY;
    if (c && !strcmp(c, "default")) q = QOS_CLASS_DEFAULT;
    else if (c && !strcmp(c, "background")) q = QOS_CLASS_BACKGROUND;
    int r = pthread_set_qos_class_self_np(q, 0);
    rt_log("[perf] %s: QoS %s: %s\n", name, c ? c : "utility", r ? strerror(r) : "ok");
}
void rt_thread_named(const char *name) {   // kernel32.c / handles.c, on the named thread
    if (!name) return;
    rt_perf_name(name);   // its group in the [sync] lines (perf_ios.c)
    low_qos(name);
    int rt = 0;
    if (g_rt && name_listed(name, "SEKIRO_RT_THREADS", "dxvk-cs")) rt = set_realtime(name);
    if (g_wg && rt && name_listed(name, "SEKIRO_WORKGROUP_THREADS", "dxvk-cs,GXRenderThread")) wg_join_self(name);
}
// tools/probes.txt: the game's frame limiter, when its frame time is up (maybe several calls a frame)
void sekiro_frame_boundary(void) {
    static uint64_t last; static int open;
    if (!g_wg || !pthread_equal(pthread_self(), g_game_main_pt)) return;
    uint64_t now = mach_absolute_time();
    if (last && now - last < (uint64_t)(8 * g_mach_per_ms)) return;   // once a frame
    if (open) os_workgroup_interval_finish(g_wg, NULL);
    open = !os_workgroup_interval_start(g_wg, now, now + (uint64_t)(16.6 * g_mach_per_ms), NULL);
    last = now;
}
static void frame_workgroup_init(void) {
    mach_timebase_info_data_t tb; mach_timebase_info(&tb);
    g_mach_per_ms = 1e6 * tb.denom / tb.numer;
    const char *r = getenv("SEKIRO_RT");
    g_rt = r && atoi(r);
    int rt = g_rt && set_realtime("game main");
    const char *e = getenv("SEKIRO_WORKGROUP");
    if (!e || !atoi(e)) return;
    if (!rt) { rt_log("[perf] frame work interval: needs SEKIRO_RT=1 (only real-time threads may join)\n"); return; }
    rt_log("[perf] creating the frame work interval\n");
    // (the third argument is an os_workgroup_attr_t, NULL for the defaults: an OSStatus pointer passed there made
    // AudioToolbox throw, "libc++abi: terminating", at the first launch with SEKIRO_WORKGROUP=1)
    g_wg = AudioWorkIntervalCreate("Sekiro frame", OS_CLOCK_MACH_ABSOLUTE_TIME, NULL);
    if (!g_wg) { rt_log("[perf] frame work interval: AudioWorkIntervalCreate failed\n"); return; }
    wg_join_self("game main");
}

static void *game_thread(void *arg) {
    (void)arg;
    pthread_setname_np("game main");
    g_game_main_pt = pthread_self();   // rt_qpc_hook
    frame_workgroup_init();
    rt_init();
    char **gargv = g_argv; int gargc = g_argc;
    if (rt_game.extra_args) {
        int ne = 0; while (rt_game.extra_args[ne]) ne++;
        char **v = calloc((size_t)(gargc + ne + 1), sizeof *v);
        memcpy(v, gargv, (size_t)gargc * sizeof *v);
        for (int i = 0; i < ne; i++) v[gargc++] = (char *)rt_game.extra_args[i];
        gargv = v;
    }
    rt_log("[boot] game folder %s\n", g_dir);
    rt_load_image(g_exe);
    if (chdir(g_dir)) { perror(g_dir); return NULL; }
    win32_init(gargc, gargv);
    CPU *c = cpu_new(8u << 20);
    rt_set_cur(c);
    rt_log("[boot] image at 0x%llx, entry 0x%llx, %d functions\n", (unsigned long long)gimage_base, (unsigned long long)gentry, ngfuncs);
    uint64_t r = guest_call(c, gentry, 0, NULL);
    rt_log("[boot] entry returned %llu\n", (unsigned long long)r);
    exit(0);
}


// Performance log (every 5 s into the log, with RT_FPS): CPU use per thread, to see what limits the frame rate.
// Threads are named by their creators (the game, DXVK) or g<guest thread id> (framework patch 0009); UIKit's main
// thread is ui-main; an unnamed system thread shows the label of the dispatch queue it is running, if any.
#include <mach/mach.h>
#include <os/proc.h>
#include <dispatch/dispatch.h>
static mach_port_t g_ui_main;
mach_port_t rt_ui_main_port;   // perf_ios.c's [cpu] lines
static void thread_label(thread_act_t t, char *name, size_t n) {
    if (t == g_ui_main) { snprintf(name, n, "ui-main"); return; }
    thread_identifier_info_data_t ii; mach_msg_type_number_t c = THREAD_IDENTIFIER_INFO_COUNT;
    if (thread_info(t, THREAD_IDENTIFIER_INFO, (thread_info_t)&ii, &c) || !ii.dispatch_qaddr) return;
    void *qp = *(void **)(uintptr_t)ii.dispatch_qaddr;
    const char *l = qp ? dispatch_queue_get_label((__bridge dispatch_queue_t)qp) : NULL;
    if (l && *l) snprintf(name, n, "q:%s", l);
}
// Speed probes (SEKIRO_PROBE=1 in the environment file): the same small piece of work timed every 5 s on the CPU and
// on the GPU, the fastest of 3 runs, in the [perf] line. Constant times mean constant clocks; times that grow while
// the game runs mean the system lowered the clocks (power or thermal limits), whatever the thermal state says.
#import <Metal/Metal.h>
#include <time.h>
#include <stdatomic.h>
#include <sys/sysctl.h>
static size_t g_probe_cpu;   // the core the fastest probe run ended on
static double cpu_probe_ms(void) {
    double best = 1e9;
    for (int r = 0; r < 3; r++) {
        uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        uint64_t x = (uint64_t)r + 1;
        for (int i = 0; i < 4000000; i++) x = x * 6364136223846793005ull + 1442695040888963407ull;   // dependent chain
        __asm__ volatile("" : : "r"(x));
        double ms = (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0) / 1e6;
        size_t cpu = 0; pthread_cpu_number_np(&cpu);
        if (ms < best) { best = ms; g_probe_cpu = cpu; }
    }
    return best;
}
// Which cores the game's main thread runs on: counted at each of its QueryPerformanceCounter calls (several a frame;
// the hook is patched into kernel32.c by build-ipa.sh), shown per 5 s in the [perf] lines with the probes.
static _Atomic uint32_t g_main_cpu[16];
static int g_probe_on;   // SEKIRO_PROBE (perf_thread)
void rt_qpc_hook(void) {
    // every 32nd call (the main thread calls QueryPerformanceCounter thousands of times a frame: counting each
    // call showed as 1-2% of its samples), and only with the probes on
    static __thread uint32_t n;
    if (!g_probe_on || (++n & 31)) return;
    if (!g_game_main_pt || !pthread_equal(pthread_self(), g_game_main_pt)) return;
    size_t cpu = 0;
    if (!pthread_cpu_number_np(&cpu) && cpu < 16) atomic_fetch_add_explicit(&g_main_cpu[cpu], 1, memory_order_relaxed);
}
// Which core numbers are performance and efficiency cores, and their speed with nothing else running: the CPU probe
// at the lowest QoS (scheduled on efficiency cores) and at the highest (performance cores), before the game starts.
static void probe_calibrate(void) {
    int np = 0, ne = 0; size_t sz = sizeof np;
    sysctlbyname("hw.perflevel0.logicalcpu", &np, &sz, NULL, 0); sz = sizeof ne;
    sysctlbyname("hw.perflevel1.logicalcpu", &ne, &sz, NULL, 0);
    char ecpus[64] = "", pcpus[64] = ""; double ems = 1e9, pms = 1e9;
    for (int pass = 0; pass < 2; pass++) {
        pthread_set_qos_class_self_np(pass ? QOS_CLASS_USER_INTERACTIVE : QOS_CLASS_BACKGROUND, 0);
        char *list = pass ? pcpus : ecpus; double *best = pass ? &pms : &ems; int o = 0;
        for (int i = 0; i < 4; i++) {
            double ms = cpu_probe_ms(); if (ms < *best) *best = ms;
            o += snprintf(list + o, 64 - (size_t)o, "%s%zu", i ? "," : "", g_probe_cpu);
        }
    }
    rt_log("[perf] cores: %d performance + %d efficiency; probe %.2f ms on cpus %s at user-interactive QoS, %.2f ms on "
           "cpus %s at background QoS\n", np, ne, pms, pcpus, ems, ecpus);
}
static double gpu_probe_ms(void) {
    static id<MTLCommandQueue> q; static id<MTLComputePipelineState> ps; static id<MTLBuffer> buf; static int failed;
    if (failed) return -1;
    if (!ps) {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        NSString *src = @"#include <metal_stdlib>\nusing namespace metal;\n"
            "kernel void spin(device uint *o [[buffer(0)]], uint id [[thread_position_in_grid]]) {\n"
            "  uint x = id; for (uint i = 0; i < 2048; i++) x = x * 1664525u + 1013904223u; o[id] = x; }\n";
        NSError *e = nil;
        id<MTLLibrary> lib = dev ? [dev newLibraryWithSource:src options:nil error:&e] : nil;
        id<MTLFunction> fn = [lib newFunctionWithName:@"spin"];
        ps = fn ? [dev newComputePipelineStateWithFunction:fn error:&e] : nil;
        q = [dev newCommandQueue];
        buf = [dev newBufferWithLength:65536 * 4 options:MTLResourceStorageModePrivate];
        if (!ps || !q || !buf) { failed = 1; rt_log("[perf] GPU probe unavailable: %s\n", e.localizedDescription.UTF8String ?: "?"); return -1; }
    }
    double best = 1e9;
    for (int r = 0; r < 3; r++) {
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
        [enc setComputePipelineState:ps]; [enc setBuffer:buf offset:0 atIndex:0];
        [enc dispatchThreads:MTLSizeMake(65536, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
        [enc endEncoding]; [cb commit]; [cb waitUntilCompleted];
        double ms = (cb.GPUEndTime - cb.GPUStartTime) * 1000.0;
        if (ms > 0 && ms < best) best = ms;
    }
    return best;
}
static void *perf_thread(void *arg) {
    pthread_setname_np("perf monitor");
    const char *pe = getenv("SEKIRO_PROBE");
    int probe = pe && atoi(pe);
    g_probe_on = probe;
    if (probe) probe_calibrate();   // leaves the thread at user-interactive QoS: the probe on a performance core
    for (;;) {
        sleep(5);
        thread_act_array_t th; mach_msg_type_number_t n = 0;
        if (task_threads(mach_task_self(), &th, &n)) continue;
        char line[2048]; int o = snprintf(line, sizeof line, "[perf]");
        for (mach_msg_type_number_t i = 0; i < n; i++) {
            thread_basic_info_data_t bi; mach_msg_type_number_t c = THREAD_BASIC_INFO_COUNT;
            if (thread_info(th[i], THREAD_BASIC_INFO, (thread_info_t)&bi, &c)) continue;
            double cpu = bi.cpu_usage / 10.0;
            if (cpu < 3.0) continue;
            char name[64] = "?"; pthread_t pt = pthread_from_mach_thread_np(th[i]);
            if (pt) pthread_getname_np(pt, name, sizeof name);
            if (!name[0] || !strcmp(name, "?")) { snprintf(name, sizeof name, "?"); thread_label(th[i], name, sizeof name); }
            if (o < 1900) o += snprintf(line + o, sizeof line - (size_t)o, " %.28s=%.0f%%", name[0] ? name : "?", cpu);
        }
        for (mach_msg_type_number_t i = 0; i < n; i++) mach_port_deallocate(mach_task_self(), th[i]);
        vm_deallocate(mach_task_self(), (vm_address_t)th, n * sizeof *th);
        NSProcessInfo *pi = NSProcessInfo.processInfo;
        o += snprintf(line + o, sizeof line - (size_t)o, " | lowPower=%d thermal=%ld", pi.lowPowerModeEnabled, (long)pi.thermalState);
        // memory left before the system's limit for the app (jetsam): the increased memory limit entitlement shows here
        o += snprintf(line + o, sizeof line - (size_t)o, " memLeft=%.0fMB", os_proc_available_memory() / 1048576.0);
        if (probe) {
            @autoreleasepool {
                double cms = cpu_probe_ms();
                o += snprintf(line + o, sizeof line - (size_t)o, " probe cpu=%.2fms@%zu gpu=%.3fms", cms, g_probe_cpu, gpu_probe_ms());
            }
            uint32_t n[16], total = 0;
            for (int i = 0; i < 16; i++) { n[i] = atomic_exchange(&g_main_cpu[i], 0); total += n[i]; }
            if (total) {
                o += snprintf(line + o, sizeof line - (size_t)o, " main@cpu");
                for (int i = 0; i < 16; i++)
                    if (n[i] * 100u >= total && o < 2000) o += snprintf(line + o, sizeof line - (size_t)o, " %d:%u%%", i, n[i] * 100u / total);
            }
        }
        { extern double cocoa_dl_interval_ms; extern int cocoa_dl_count;
          if (cocoa_dl_count) { o += snprintf(line + o, sizeof line - (size_t)o, " displayLink=%.2fms", cocoa_dl_interval_ms / cocoa_dl_count); cocoa_dl_interval_ms = 0; cocoa_dl_count = 0; } }
        rt_log("%s\n", line);
        rt_perf_report();   // [cpu], [power] and [sync] lines (perf_ios.c)
    }
    return NULL;
}

// Sampling profiler (SEKIRO_SAMPLE=1 in the environment file): where each thread's time goes, from its program
// counter. Every 2 ms each thread that used at least 2 % of a core in the last second (the list is renewed every
// second) is sampled: blocked (not running: its run state) or its PC (thread_get_state). Every 15 s, per thread name:
// the share of samples blocked, running in the kernel (libsystem_kernel: system calls) and, of the rest (busy), the
// shares in translated DXVK (dxgi/d3d11 module range), the translated game, the other translated modules (fmod,
// oodle, bink), the runtime (everything else in the app: rt, win32, vk_ios, native helpers), KosmicKrisp, Metal and
// the other system libraries, with the most frequent functions; then which translated game functions called the
// runtime, kernel and system code the thread ran (the first return address in the frame chain that is translated
// code), and the cores each category used, summed over the threads. A thread blocked in an IOKit call (a Metal wait)
// counts as blocked, not as busy in "system" as it did before.
// The cumulative counts of every translated function sampled go to Documents/Sekiro-profile.txt at each report
// (the hot code for an order file or for choosing what to look at).
#include <dlfcn.h>
#include <time.h>
#define SMP_LABELS 48
#define SMP_SLOTS 8192
#define SMP_CSLOTS 1024
enum { SMP_KERNEL, SMP_DXVK, SMP_GAME, SMP_LIBS, SMP_RUNTIME, SMP_KK, SMP_METAL, SMP_SYSTEM, SMP_OTHER, SMP_NCAT };
static const char *const smp_cat_name[SMP_NCAT] = {
    "kernel", "DXVK", "game", "fmod/oodle/bink", "runtime", "KosmicKrisp", "Metal", "system", "other" };
typedef struct { uint64_t pc; uint32_t n; } SmpSlot;
typedef struct {
    char name[32]; uint64_t samples, blocked, dropped, ncaller, nnocaller;
    SmpSlot slot[SMP_SLOTS];
    SmpSlot caller[SMP_CSLOTS];   // return addresses into translated code, for the samples outside it
} SmpLabel;
static SmpLabel *smp_labels;
static int smp_nlabels;
static const void *smp_exe;
static uint64_t smp_game_lo, smp_game_hi;   // host code of the translated game functions (gfuncs)
static uint64_t smp_mod_lo[8], smp_mod_hi[8]; static int smp_nmod;   // and of the translated DLLs (fmod, oodle, bink)

static SmpLabel *smp_label(const char *name) {
    for (int i = 0; i < smp_nlabels; i++) if (!strcmp(smp_labels[i].name, name)) return &smp_labels[i];
    if (smp_nlabels == SMP_LABELS) return NULL;
    SmpLabel *l = &smp_labels[smp_nlabels++];
    snprintf(l->name, sizeof l->name, "%s", name);
    return l;
}
static int smp_put(SmpSlot *slots, uint64_t nslots, int shift, uint64_t pc) {
    uint64_t h = (pc * 0x9E3779B97F4A7C15ull) >> shift;
    for (uint64_t i = 0; i < 64; i++) {
        SmpSlot *e = &slots[(h + i) & (nslots - 1)];
        if (e->pc == pc) { e->n++; return 1; }
        if (!e->pc) { e->pc = pc; e->n = 1; return 1; }
    }
    return 0;
}
static void smp_add(SmpLabel *l, uint64_t pc) {
    l->samples++;
    if (!smp_put(l->slot, SMP_SLOTS, 51, pc)) l->dropped++;
}
static int smp_in_game(uint64_t a) {
    if (a >= smp_game_lo && a < smp_game_hi) return 1;
    for (int i = 0; i < smp_nmod; i++) if (a >= smp_mod_lo[i] && a < smp_mod_hi[i]) return 1;
    return 0;
}
// the first return address into translated code: the link register (a leaf, a system call stub) or one of the
// return addresses of the frame chain (read with vm_read_overwrite: a stale frame pointer reads nothing, not a fault)
static uint64_t smp_guest_caller(const arm_thread_state64_t *st) {
    uint64_t lr = (uint64_t)arm_thread_state64_get_lr(*st);
    if (smp_in_game(lr)) return lr;
    uint64_t fp = (uint64_t)arm_thread_state64_get_fp(*st);
    for (int k = 0; k < 10 && fp && !(fp & 7); k++) {
        uint64_t rec[2]; vm_size_t got = 0;
        if (vm_read_overwrite(mach_task_self(), (vm_address_t)fp, sizeof rec, (vm_address_t)rec, &got) || got != sizeof rec) break;
        if (smp_in_game(rec[1])) return rec[1];
        if (rec[0] <= fp) break;   // frames go up the stack
        fp = rec[0];
    }
    return 0;
}
static int smp_classify(uint64_t pc, Dl_info *di) {
    if (!dladdr((void *)(uintptr_t)pc, di) || !di->dli_fname) return SMP_OTHER;
    const char *f = strrchr(di->dli_fname, '/'); f = f ? f + 1 : di->dli_fname;
    if (di->dli_fbase == smp_exe) {
        const char *s = di->dli_sname;
        if (s && s[0] == 'F' && s[1] == '_') {
            uint64_t a = strtoull(s + 2, NULL, 16);
            if (a >= 0x146000000ull && a < 0x146900000ull) return SMP_DXVK;
            if (a >= 0x145000000ull && a < 0x146000000ull) return SMP_LIBS;
            return SMP_GAME;
        }
        return SMP_RUNTIME;
    }
    if (!strcmp(f, "libsystem_kernel.dylib")) return SMP_KERNEL;
    if (strstr(f, "kosmickrisp")) return SMP_KK;
    if (strstr(di->dli_fname, "/Metal") || strstr(f, "AGX") || strstr(f, "IOGPU") || strstr(f, "IOAccel")) return SMP_METAL;
    return SMP_SYSTEM;
}
typedef struct { uintptr_t addr; const char *name; uint64_t n; int cat; } SmpSym;
static int smp_sym_cmp(const void *a, const void *b) {
    const SmpSym *x = a, *y = b; return y->n > x->n ? 1 : y->n < x->n ? -1 : 0;
}
// cumulative counts per translated function (all threads, and the game's main thread), for Sekiro-profile.txt
#define SMP_PROF 65536
typedef struct { uintptr_t addr; const char *name; uint64_t all, main; } SmpProf;
static SmpProf *smp_prof;
static char smp_prof_path[PATH_MAX];
static void smp_prof_add(uintptr_t a, const char *name, uint64_t n, int main) {
    if (!smp_prof) return;
    uint64_t h = ((uint64_t)a * 0x9E3779B97F4A7C15ull) >> 48;
    for (uint64_t j = 0; j < 256; j++) {
        SmpProf *e = &smp_prof[(h + j) & (SMP_PROF - 1)];
        if (e->addr == a || !e->addr) { e->addr = a; e->name = name; e->all += n; if (main) e->main += n; return; }
    }
}
static int smp_prof_cmp(const void *a, const void *b) {
    const SmpProf *x = a, *y = b; return y->all > x->all ? 1 : y->all < x->all ? -1 : 0;
}
static void smp_prof_write(void) {
    if (!smp_prof || !smp_prof_path[0]) return;
    static SmpProf sorted[SMP_PROF];
    memcpy(sorted, smp_prof, sizeof sorted);
    qsort(sorted, SMP_PROF, sizeof *sorted, smp_prof_cmp);
    char tmp[PATH_MAX + 8]; snprintf(tmp, sizeof tmp, "%s.tmp", smp_prof_path);
    FILE *f = fopen(tmp, "w"); if (!f) return;
    fprintf(f, "# samples (all threads, game main thread) per translated function, cumulative (SEKIRO_SAMPLE)\n");
    for (int i = 0; i < SMP_PROF && sorted[i].all; i++)
        fprintf(f, "%llu %llu %s\n", (unsigned long long)sorted[i].all, (unsigned long long)sorted[i].main, sorted[i].name ? sorted[i].name : "?");
    fclose(f);
    rename(tmp, smp_prof_path);
}
static void smp_dump(uint64_t ticks) {
    static SmpSym syms[4096], cs[1024];
    uint64_t total[SMP_NCAT] = {0}, total_blocked = 0;
    for (int li = 0; li < smp_nlabels; li++) {
        SmpLabel *l = &smp_labels[li];
        int is_main = !strcmp(l->name, "game main");
        uint64_t cat[SMP_NCAT] = {0};
        memset(syms, 0, sizeof syms);
        for (int i = 0; i < SMP_SLOTS; i++) {
            if (!l->slot[i].pc) continue;
            Dl_info di = {0};
            int k = smp_classify(l->slot[i].pc, &di);
            cat[k] += l->slot[i].n;
            if (k == SMP_KERNEL) continue;
            uintptr_t a = di.dli_saddr ? (uintptr_t)di.dli_saddr : (uintptr_t)l->slot[i].pc;
            if (k == SMP_GAME || k == SMP_LIBS) smp_prof_add(a, di.dli_sname, l->slot[i].n, is_main);
            uint64_t h = ((uint64_t)a * 0x9E3779B97F4A7C15ull) >> 52;
            for (uint64_t j = 0; j < 64; j++) {
                SmpSym *e = &syms[(h + j) & 4095];
                if (e->addr == a) { e->n += l->slot[i].n; break; }
                if (!e->addr) { e->addr = a; e->name = di.dli_sname; e->n = l->slot[i].n; e->cat = k; break; }
            }
        }
        cat[SMP_OTHER] += l->dropped;
        for (int k = 0; k < SMP_NCAT; k++) total[k] += cat[k];
        total_blocked += l->blocked;
        uint64_t running = l->samples - l->blocked, busy = running - cat[SMP_KERNEL];
        if (l->samples >= 200 && busy >= 50) {
            char line[2048];
            int o = snprintf(line, sizeof line, "[sample] %s: %llu samples, blocked %.0f%%, kernel %.0f%% | busy %.0f%%:", l->name,
                             (unsigned long long)l->samples, 100.0 * l->blocked / l->samples, 100.0 * cat[SMP_KERNEL] / l->samples,
                             100.0 * busy / l->samples);
            for (int k = 1; k < SMP_NCAT; k++)
                if (cat[k] * 200 >= busy)
                    o += snprintf(line + o, sizeof line - (size_t)o, " %s %.0f%%", smp_cat_name[k], 100.0 * cat[k] / busy);
            qsort(syms, 4096, sizeof *syms, smp_sym_cmp);
            o += snprintf(line + o, sizeof line - (size_t)o, " | top:");
            for (int i = 0; i < 14 && syms[i].n && o < 1900; i++)
                o += snprintf(line + o, sizeof line - (size_t)o, " %s %.1f%%",
                              syms[i].name ? syms[i].name : "?", 100.0 * syms[i].n / busy);
            rt_log("%s\n", line);
            // the translated functions behind the runtime/kernel/system time (share of all running samples)
            if (l->ncaller + l->nnocaller >= 50) {
                memset(cs, 0, sizeof cs);
                for (int i = 0; i < SMP_CSLOTS; i++) {
                    if (!l->caller[i].pc) continue;
                    Dl_info di = {0}; dladdr((void *)(uintptr_t)l->caller[i].pc, &di);
                    uintptr_t a = di.dli_saddr ? (uintptr_t)di.dli_saddr : (uintptr_t)l->caller[i].pc;
                    uint64_t h = ((uint64_t)a * 0x9E3779B97F4A7C15ull) >> 54;
                    for (uint64_t j = 0; j < 64; j++) {
                        SmpSym *e = &cs[(h + j) & 1023];
                        if (e->addr == a) { e->n += l->caller[i].n; break; }
                        if (!e->addr) { e->addr = a; e->name = di.dli_sname; e->n = l->caller[i].n; break; }
                    }
                }
                qsort(cs, 1024, sizeof *cs, smp_sym_cmp);
                o = snprintf(line, sizeof line, "[sample] %s: outside translated code %.0f%% of running, from:", l->name,
                             running ? 100.0 * (l->ncaller + l->nnocaller) / running : 0);
                for (int i = 0; i < 10 && cs[i].n && o < 1900; i++)
                    o += snprintf(line + o, sizeof line - (size_t)o, " %s %.1f%%", cs[i].name ? cs[i].name : "?", 100.0 * cs[i].n / running);
                if (l->nnocaller) o += snprintf(line + o, sizeof line - (size_t)o, " (no translated caller %.1f%%)", 100.0 * l->nnocaller / running);
                rt_log("%s\n", line);
            }
        }
        memset(l->slot, 0, sizeof l->slot);
        memset(l->caller, 0, sizeof l->caller);
        l->samples = l->blocked = l->dropped = l->ncaller = l->nnocaller = 0;
    }
    if (!ticks) return;
    char line[512];
    int o = snprintf(line, sizeof line, "[sample] cores over all sampled threads:");
    for (int k = 0; k < SMP_NCAT; k++)
        o += snprintf(line + o, sizeof line - (size_t)o, " %s %.2f", smp_cat_name[k], (double)total[k] / ticks);
    rt_log("%s (blocked %.2f thread-equivalents)\n", line, (double)total_blocked / ticks);
    smp_prof_write();
}
static void *sample_thread(void *arg) {
    (void)arg;
    pthread_setname_np("sampler");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    smp_labels = calloc(SMP_LABELS, sizeof *smp_labels);
    smp_prof = calloc(SMP_PROF, sizeof *smp_prof);
    smp_exe = _dyld_get_image_header(0);
    if (!smp_labels) return NULL;
    smp_game_lo = UINT64_MAX;
    for (int i = 0; i < ngfuncs; i++) {
        uint64_t a = (uint64_t)(uintptr_t)gfuncs[i].fn;
        if (a < smp_game_lo) smp_game_lo = a;
        if (a > smp_game_hi) smp_game_hi = a;
    }
    smp_game_hi += 0x10000;   // (the last function's code)
    static const char *const mods[] = { "fmodex64", "fmod_event64", "oo2core_6_win64", "bink2w64" };
    for (int m = 0; m < 4; m++) {
        const GModule *g = rt_find_module(mods[m]);
        if (!g || !g->nfuncs || smp_nmod == 8) continue;
        uint64_t lo = UINT64_MAX, hi = 0;
        for (int i = 0; i < g->nfuncs; i++) { uint64_t a = (uint64_t)(uintptr_t)g->funcs[i].fn; if (a < lo) lo = a; if (a > hi) hi = a; }
        smp_mod_lo[smp_nmod] = lo; smp_mod_hi[smp_nmod++] = hi + 0x10000;
    }
    @autoreleasepool {
        NSString *d = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
        if (d) snprintf(smp_prof_path, sizeof smp_prof_path, "%s/Sekiro-profile.txt", d.fileSystemRepresentation);
    }
    rt_log("[sample] sampling the busy threads every 2 ms (SEKIRO_SAMPLE); translated code 0x%llx-0x%llx\n",
           (unsigned long long)smp_game_lo, (unsigned long long)smp_game_hi);
    mach_port_t self = mach_thread_self();
    thread_act_t tracked[64]; SmpLabel *label[64]; int nt = 0;
    uint64_t ticks = 0, last_list = 0, last_dump = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    for (;;) {
        uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (now - last_list >= 1000000000ull) {
            for (int i = 0; i < nt; i++) mach_port_deallocate(mach_task_self(), tracked[i]);
            nt = 0;
            thread_act_array_t th; mach_msg_type_number_t n = 0;
            if (!task_threads(mach_task_self(), &th, &n)) {
                for (mach_msg_type_number_t i = 0; i < n; i++) {
                    int keep = 0;
                    thread_basic_info_data_t bi; mach_msg_type_number_t c = THREAD_BASIC_INFO_COUNT;
                    if (th[i] != self && nt < 64 && !thread_info(th[i], THREAD_BASIC_INFO, (thread_info_t)&bi, &c) &&
                        bi.cpu_usage >= 20) {
                        char name[64] = "?"; pthread_t pt = pthread_from_mach_thread_np(th[i]);
                        if (pt) pthread_getname_np(pt, name, sizeof name);
                        if (!name[0] || !strcmp(name, "?")) { snprintf(name, sizeof name, "?"); thread_label(th[i], name, sizeof name); }
                        SmpLabel *l = smp_label(name);
                        if (l) { tracked[nt] = th[i]; label[nt] = l; nt++; keep = 1; }
                    }
                    if (!keep) mach_port_deallocate(mach_task_self(), th[i]);
                }
                vm_deallocate(mach_task_self(), (vm_address_t)th, n * sizeof *th);
            }
            last_list = now;
        }
        for (int i = 0; i < nt; i++) {
            thread_basic_info_data_t bi; mach_msg_type_number_t bc = THREAD_BASIC_INFO_COUNT;
            if (thread_info(tracked[i], THREAD_BASIC_INFO, (thread_info_t)&bi, &bc) == KERN_SUCCESS && bi.run_state != TH_STATE_RUNNING) {
                label[i]->samples++; label[i]->blocked++;
                continue;
            }
            arm_thread_state64_t st; mach_msg_type_number_t c = ARM_THREAD_STATE64_COUNT;
            if (thread_get_state(tracked[i], ARM_THREAD_STATE64, (thread_state_t)&st, &c) != KERN_SUCCESS) continue;
            uint64_t pc = (uint64_t)arm_thread_state64_get_pc(st);
            smp_add(label[i], pc);
            if (!smp_in_game(pc)) {
                uint64_t ra = smp_guest_caller(&st);
                if (ra && smp_put(label[i]->caller, SMP_CSLOTS, 54, ra)) label[i]->ncaller++;
                else label[i]->nnocaller++;
            }
        }
        ticks++;
        if (now - last_dump >= 15000000000ull) { smp_dump(ticks); ticks = 0; last_dump = now; }
        usleep(2000);
    }
    return NULL;
}

static void start_game(void) {
    g_ui_main = pthread_mach_thread_np(pthread_self());   // (called on UIKit's main thread) for the [perf] lines
    rt_ui_main_port = g_ui_main;
    const char *smp = getenv("SEKIRO_SAMPLE");
    if (smp && atoi(smp)) { pthread_t ps; pthread_create(&ps, NULL, sample_thread, NULL); pthread_detach(ps); }
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 64u << 20);
    // the game's main thread is what the frame waits on: the scheduler's highest class (patch 0009 gives the
    // threads it creates user-initiated)
    pthread_attr_set_qos_class_np(&at, QOS_CLASS_USER_INTERACTIVE, 0);
    pthread_t t;
    pthread_t pm; pthread_create(&pm, NULL, perf_thread, NULL); pthread_detach(pm);
    if (pthread_create(&t, &at, game_thread, NULL)) rt_log("[boot] cannot start the game thread\n");
    pthread_detach(t);
}

static void fatal(UIViewController *root, NSString *title, NSString *msg) {
    UIAlertController *a = [UIAlertController alertControllerWithTitle:title message:msg preferredStyle:UIAlertControllerStyleAlert];
    [a addAction:[UIAlertAction actionWithTitle:@"Quit" style:UIAlertActionStyleDestructive handler:^(UIAlertAction *x) { exit(0); }]];
    [root presentViewController:a animated:YES completion:nil];
}

static int is_game_dir(const char *d) {
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s/%s", d, rt_game.exe);
    return access(p, R_OK) == 0;
}

@interface RTSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(strong) UIWindow *window;
@end
@interface RTiOSDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation RTiOSDelegate
- (UISceneConfiguration *)application:(UIApplication *)app configurationForConnectingSceneSession:(UISceneSession *)s options:(UISceneConnectionOptions *)o {
    UISceneConfiguration *c = [[UISceneConfiguration alloc] initWithName:@"Default" sessionRole:s.role];
    c.delegateClass = [RTSceneDelegate class];
    return c;
}
- (UIInterfaceOrientationMask)application:(UIApplication *)a supportedInterfaceOrientationsForWindow:(UIWindow *)w { return UIInterfaceOrientationMaskLandscape; }
@end
@implementation RTSceneDelegate
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)opts {
    UIApplication *app = UIApplication.sharedApplication;
    static int started; if (started++) return;
    setvbuf(stderr, NULL, _IONBF, 0);
    { NSString *d0 = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject; rotate_logs(d0); freopen(log_path(d0).fileSystemRepresentation, "w", stderr); setvbuf(stderr, NULL, _IONBF, 0); fprintf(stderr, "[boot] launched, strip claimed: %d\n", rt_guest_strip_claimed()); }
    // Documents/<log_name>.env: NAME=VALUE lines, set before anything starts and over the defaults below, so a
    // setting can change on the device without a new build (pushed over USB or written in the Files app), e.g.
    // SEKIRO_METALFX=1, DXVK_HUD=fps, MESA_* driver options. '#' starts a comment line.
    {
        NSString *d0 = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
        NSString *path = [d0 stringByAppendingPathComponent:[NSString stringWithFormat:@"%s.env", rt_game.log_name]];
        NSString *text = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:nil];
        for (NSString *raw in [text componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
            NSString *line = [raw stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
            NSRange eq = [line rangeOfString:@"="];
            if (!line.length || [line hasPrefix:@"#"] || eq.location == NSNotFound || eq.location == 0) continue;
            NSString *k = [[line substringToIndex:eq.location] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
            NSString *v = [[line substringFromIndex:eq.location + 1] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
            setenv(k.UTF8String, v.UTF8String, 1);
            fprintf(stderr, "[boot] env %s=%s (%s)\n", k.UTF8String, v.UTF8String, path.lastPathComponent.UTF8String);
        }
    }
    // SEKIRO_AB=<variable>: an A/B of two benchmark runs without changing files between them. The variable is 1 at one
    // launch and 0 at the next (a launch count in Documents/Sekiro-ab.txt), and the log says which: run the game an even
    // number of times, then compare the logs of each side (ios/tools/bench/README.md).
    // SEKIRO_VARIANTS=A=1,B=2|A=0|...: the same with any number of configurations, one per launch in turn (each a
    // comma-separated list of assignments), e.g. SEKIRO_RT=0|SEKIRO_RT=1|SEKIRO_RT=1,SEKIRO_WORKGROUP=1.
    {
        const char *vs = getenv("SEKIRO_VARIANTS");
        if (vs && *vs) {
            NSString *d = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
            NSString *f = [d stringByAppendingPathComponent:@"Sekiro-ab.txt"];
            long n = [[NSString stringWithContentsOfFile:f encoding:NSUTF8StringEncoding error:nil] integerValue] + 1;
            [[NSString stringWithFormat:@"%ld\n", n] writeToFile:f atomically:YES encoding:NSUTF8StringEncoding error:nil];
            NSArray<NSString *> *all = [@(vs) componentsSeparatedByString:@"|"];
            NSString *v = all[(NSUInteger)((n - 1) % (long)all.count)];
            for (NSString *as in [v componentsSeparatedByString:@","]) {
                NSRange eq = [as rangeOfString:@"="];
                if (eq.location == NSNotFound) continue;
                NSString *k = [[as substringToIndex:eq.location] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
                NSString *val = [[as substringFromIndex:eq.location + 1] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
                setenv(k.UTF8String, val.UTF8String, 1);
            }
            fprintf(stderr, "[bench] A/B launch %ld: variant %ld/%lu: %s\n", n, (n - 1) % (long)all.count + 1,
                    (unsigned long)all.count, v.UTF8String);
        }
    }
    {
        const char *ab = getenv("SEKIRO_AB");
        if (ab && *ab) {
            NSString *d = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
            NSString *f = [d stringByAppendingPathComponent:@"Sekiro-ab.txt"];
            long n = [[NSString stringWithContentsOfFile:f encoding:NSUTF8StringEncoding error:nil] integerValue] + 1;
            [[NSString stringWithFormat:@"%ld\n", n] writeToFile:f atomically:YES encoding:NSUTF8StringEncoding error:nil];
            setenv(ab, n % 2 ? "1" : "0", 1);
            fprintf(stderr, "[bench] A/B launch %ld: %s=%s\n", n, ab, n % 2 ? "1" : "0");
        }
    }
    // <prefix>_METALFX=1: KosmicKrisp scales each frame up to the screen's pixels with MetalFX (DOOM-Recomp
    // ios/patches/mesa/0004, which works on framework patch 0002's Metal 3 present)
    {
        const char *fx = rt_game_env("METALFX");
        if (fx && *fx == '1') {
            setenv("MESA_KK_LEGACY_PRESENT", "1", 0);
            setenv("MESA_KK_METALFX", "1", 0);
            char s[32]; snprintf(s, sizeof s, "%g", (double)((UIWindowScene *)scene).screen.nativeScale);
            setenv("MESA_KK_METALFX_SCALE", s, 0);   // the screen's pixels per point
        }
    }
    { char exe[PATH_MAX]; uint32_t n = sizeof exe; if (!_NSGetExecutablePath(exe, &n)) setenv("RT_VULKAN_LIB", exe, 0); }   // vk_ios.c
    // translated DLLs the app ships (DXVK's d3d11/dxgi) are mapped from the bundle (framework patch 0003)
    setenv("RT_MODULE_DIR", NSBundle.mainBundle.resourcePath.fileSystemRepresentation, 0);
    setenv("RT_LIST_MODES", "1", 0);   // log the display modes offered to the game (display_ios.c)
    setenv("DXVK_LOG_LEVEL", "warn", 0);   // DXVK's logs (sekiro_d3d11.log, sekiro_dxgi.log in the game folder): warnings and errors
    // native DXVK names its logs and app profile after the Windows executable instead of the iOS one
    setenv("DXVK_GUEST_EXE", rt_game.exe, 0);
    // KosmicKrisp's on-disk shader cache (DOOM-Recomp ios/patches/mesa/0002): compiled pipelines kept across launches,
    // in Library/Caches (the system may clear it when the device runs low on space, never while the app runs)
    {
        NSString *caches = NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES).firstObject;
        setenv("MESA_SHADER_CACHE_DIR", [caches stringByAppendingPathComponent:@"mesa_shader_cache"].fileSystemRepresentation, 0);
    }
    NSString *docs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
    if (getenv("RT_LOG_FILE")) freopen(log_path(docs).fileSystemRepresentation, "w", stderr);
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
    UIViewController *root = cocoa_ios_root();
    self.window.rootViewController = root;
    [self.window makeKeyAndVisible];
    cocoa_ios_start();
    app.idleTimerDisabled = YES;
    // No HTTP (online services fail slowly offline); <env_prefix>_ONLINE_LOGIN=1 turns it back on.
    setenv("RT_FPS", "1", 0);
    { const char *on = rt_game_env("ONLINE_LOGIN"); if (!(on && *on == '1')) setenv("RT_NO_HTTP", "1", 0); }

    AVAudioSession *as = AVAudioSession.sharedInstance;
    [as setCategory:AVAudioSessionCategoryPlayback mode:AVAudioSessionModeDefault options:0 error:nil];
    [as setPreferredSampleRate:48000 error:nil];
    [as setActive:YES error:nil];

    if (!rt_guest_strip_claimed()) {
        rt_log("[boot] the guest address range 0x140000000 was not available in this launch\n");
        dispatch_async(dispatch_get_main_queue(), ^{
            fatal(root, @"Couldn't reserve memory",
                  @"iOS placed something in the address range the game needs. This happens on some launches. Quit and open the app again.");
        });
        return;
    }
    const char *env = rt_game_env("GAME_DIR");
    snprintf(g_dir, sizeof g_dir, "%s", env && *env ? env : [docs stringByAppendingPathComponent:@(rt_game.steam_folder)].fileSystemRepresentation);
    if (!is_game_dir(g_dir)) {
        NSString *msg = [NSString stringWithFormat:@"Copy the contents of your %s folder, the one containing %s, to the app's Documents/%s folder (Apple Devices or Finder > this iPhone > Files), then reopen the app.", rt_game.name, rt_game.exe, rt_game.steam_folder];
        dispatch_async(dispatch_get_main_queue(), ^{ fatal(root, @"Game files not found", msg); });
        return;
    }
    snprintf(g_exe, sizeof g_exe, "%s/%s", g_dir, rt_game.exe);
    // DXVK's logs (sekiro_d3d11.log) in the game folder, as the translated DXVK wrote them (native DXVK's default is
    // the working directory at its first message)
    setenv("DXVK_LOG_PATH", g_dir, 0);
    if (rt_game.image) {
        NSString *img = [NSBundle.mainBundle.resourcePath stringByAppendingPathComponent:@(rt_game.image)];
        if ([NSFileManager.defaultManager fileExistsAtPath:img]) snprintf(g_exe, sizeof g_exe, "%s", img.fileSystemRepresentation);
    }
    // The image must be the one the code was translated from (for Sekiro: the unpacked exe, not Steam's).
    uint64_t isz = pe_image_size(g_exe);
    rt_log("[boot] image %s (SizeOfImage 0x%llx, translated 0x%llx)\n", g_exe, (unsigned long long)isz, (unsigned long long)gimage_size);
    if (isz != gimage_size) {
        NSString *msg = [NSString stringWithFormat:@"%s is not the executable this app was built from (SizeOfImage 0x%llx, expected 0x%llx).", g_exe, (unsigned long long)isz, (unsigned long long)gimage_size];
        dispatch_async(dispatch_get_main_queue(), ^{ fatal(root, @"Wrong game executable", msg); });
        return;
    }
    static char *argv0[] = { NULL, NULL };
    argv0[0] = (char *)rt_game.name;
    g_argc = 1; g_argv = argv0;
    start_game();
}
@end

int main(int argc, char **argv) {
    @autoreleasepool { return UIApplicationMain(argc, argv, nil, NSStringFromClass([RTiOSDelegate class])); }
}
