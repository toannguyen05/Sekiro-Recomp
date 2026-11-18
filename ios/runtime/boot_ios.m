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

// SizeOfImage from a PE file's optional header, or 0
static uint64_t pe_image_size(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return 0;
    uint8_t h[0x400] = {0}; size_t n = fread(h, 1, sizeof h, f); fclose(f);
    if (n < 0x40 || h[0] != 'M' || h[1] != 'Z') return 0;
    uint32_t pe = *(uint32_t *)(h + 0x3c);
    if (pe + 24 + 60 > n || memcmp(h + pe, "PE\0\0", 4)) return 0;
    return *(uint32_t *)(h + pe + 24 + 56);
}

static void *game_thread(void *arg) {
    (void)arg;
    pthread_setname_np("game main");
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
#include <dispatch/dispatch.h>
static mach_port_t g_ui_main;
static void thread_label(thread_act_t t, char *name, size_t n) {
    if (t == g_ui_main) { snprintf(name, n, "ui-main"); return; }
    thread_identifier_info_data_t ii; mach_msg_type_number_t c = THREAD_IDENTIFIER_INFO_COUNT;
    if (thread_info(t, THREAD_IDENTIFIER_INFO, (thread_info_t)&ii, &c) || !ii.dispatch_qaddr) return;
    void *qp = *(void **)(uintptr_t)ii.dispatch_qaddr;
    const char *l = qp ? dispatch_queue_get_label((__bridge dispatch_queue_t)qp) : NULL;
    if (l && *l) snprintf(name, n, "q:%s", l);
}
static void *perf_thread(void *arg) {
    pthread_setname_np("perf monitor");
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
        { extern double cocoa_dl_interval_ms; extern int cocoa_dl_count;
          if (cocoa_dl_count) { o += snprintf(line + o, sizeof line - (size_t)o, " displayLink=%.2fms", cocoa_dl_interval_ms / cocoa_dl_count); cocoa_dl_interval_ms = 0; cocoa_dl_count = 0; } }
        rt_log("%s\n", line);
    }
    return NULL;
}

static void start_game(void) {
    g_ui_main = pthread_mach_thread_np(pthread_self());   // (called on UIKit's main thread) for the [perf] lines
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
    { NSString *d0 = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject; freopen(log_path(d0).fileSystemRepresentation, "w", stderr); setvbuf(stderr, NULL, _IONBF, 0); fprintf(stderr, "[boot] launched, strip claimed: %d\n", rt_guest_strip_claimed()); }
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
