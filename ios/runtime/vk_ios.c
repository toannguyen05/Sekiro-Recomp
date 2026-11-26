// iOS has no Vulkan loader. The runtime's vulkan.c bootstraps through dlsym("vkGetInstanceProcAddr") on whatever
// RT_VULKAN_LIB names; boot_ios.m points that at this executable, and this function forwards to the KosmicKrisp ICD
// (Frameworks/libvulkan_kosmickrisp.dylib), which only exports vk_icdGetInstanceProcAddr.
// It also does the loader's own jobs that DXVK relies on (layer enumeration) and reports one feature KosmicKrisp
// lacks but DXVK requires (see spoof_features).
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <time.h>
void rt_log(const char *fmt, ...);

typedef PFN_vkVoidFunction (*PFN_gipa)(VkInstance instance, const char *name);
static PFN_gipa icd_gipa;

// Layers are the Vulkan loader's business (an ICD returns NULL for these), and this is the loader here: there are
// none. DXVK enumerates instance layers first thing; a NULL pointer there aborted its instance creation.
static VkResult VKAPI_CALL no_instance_layers(uint32_t *count, VkLayerProperties *props) { (void)props; if (count) *count = 0; return VK_SUCCESS; }
static VkResult VKAPI_CALL no_device_layers(VkPhysicalDevice pd, uint32_t *count, VkLayerProperties *props) { (void)pd; (void)props; if (count) *count = 0; return VK_SUCCESS; }

// DXVK requires fillModeNonSolid (D3D11 wireframe), which KosmicKrisp does not report: Metal has no point fill
// mode. KosmicKrisp ignores polygonMode, so a wireframe draw comes out filled: a visual difference where a game
// draws wireframe, no failure. The feature is reported as supported and left out of the driver's device request.
static PFN_vkGetPhysicalDeviceFeatures real_features;
static PFN_vkGetPhysicalDeviceFeatures2 real_features2;
static PFN_vkCreateDevice real_create_device;
static void spoof_features(VkPhysicalDeviceFeatures *f) { f->fillModeNonSolid = VK_TRUE; }
static void VKAPI_CALL features(VkPhysicalDevice pd, VkPhysicalDeviceFeatures *f) { real_features(pd, f); spoof_features(f); }
static void VKAPI_CALL features2(VkPhysicalDevice pd, VkPhysicalDeviceFeatures2 *f) { real_features2(pd, f); spoof_features(&f->features); }

// DXVK 2.7 also requires VK_KHR_pipeline_library, which KosmicKrisp lacks, but only creates pipeline libraries
// when the driver has VK_EXT_graphics_pipeline_library (DxvkDevice::canUseGraphicsPipelineLibrary), which
// KosmicKrisp lacks too: the extension is listed for DXVK and left out of the driver's device request.
static PFN_vkEnumerateDeviceExtensionProperties real_device_extensions;
static int added_pipeline_library;
// VK_KHR_present_wait is not offered. KosmicKrisp ends vkWaitForPresentKHR in -[CAMetalDrawable
// addPresentedHandler:], when the frame is on the screen (a refresh or more after the GPU is done), and DXVK holds the
// game's Present() on that wait: with a frame latency of 1 it capped Sekiro at 48 fps on a 120 Hz screen with the GPU
// partly idle. Without the extension DXVK counts a frame done when its GPU work completes (Presenter::signalFrame);
// nextDrawable still keeps the game in step with the display. RT_VK_PRESENT_WAIT=1 offers it again.
static int hidden_extension(const char *e) {
    static int keep = -1;
    if (keep < 0) keep = getenv("RT_VK_PRESENT_WAIT") != NULL;
    return !keep && (!strcmp(e, "VK_KHR_present_wait") || !strcmp(e, "VK_KHR_present_wait2"));
}
static VkResult VKAPI_CALL device_extensions(VkPhysicalDevice pd, const char *layer, uint32_t *count, VkExtensionProperties *props) {
    if (layer) return real_device_extensions(pd, layer, count, props);
    uint32_t n = 0;
    VkResult r = real_device_extensions(pd, NULL, &n, NULL);
    if (r < 0) return r;
    VkExtensionProperties *all = calloc(n + 1, sizeof *all);
    if (!all) return VK_ERROR_OUT_OF_HOST_MEMORY;
    r = real_device_extensions(pd, NULL, &n, all);
    if (r < 0) { free(all); return r; }
    uint32_t kept = 0;
    for (uint32_t i = 0; i < n; i++) if (!hidden_extension(all[i].extensionName)) all[kept++] = all[i];
    n = kept;
    int have = 0;
    for (uint32_t i = 0; i < n; i++) if (!strcmp(all[i].extensionName, VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME)) have = 1;
    if (!have) {
        snprintf(all[n].extensionName, sizeof all[n].extensionName, "%s", VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
        all[n++].specVersion = 1;
        added_pipeline_library = 1;
    }
    if (!props) { *count = n; free(all); return VK_SUCCESS; }
    uint32_t k = *count < n ? *count : n;
    memcpy(props, all, k * sizeof *all);
    *count = k;
    free(all);
    return k < n ? VK_INCOMPLETE : VK_SUCCESS;
}

static VkResult VKAPI_CALL create_device(VkPhysicalDevice pd, const VkDeviceCreateInfo *ci, const VkAllocationCallbacks *alloc, VkDevice *dev) {
    // the request may carry fillModeNonSolid in pEnabledFeatures or in a VkPhysicalDeviceFeatures2 in pNext:
    // clear it for the driver's call and put the caller's structures back as they were
    VkPhysicalDeviceFeatures *f = (VkPhysicalDeviceFeatures *)ci->pEnabledFeatures, *f2 = NULL;
    for (VkBaseOutStructure *s = (VkBaseOutStructure *)ci->pNext; s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) f2 = &((VkPhysicalDeviceFeatures2 *)s)->features;
    VkBool32 had = f ? f->fillModeNonSolid : VK_FALSE, had2 = f2 ? f2->fillModeNonSolid : VK_FALSE;
    if (f) f->fillModeNonSolid = VK_FALSE;
    if (f2) f2->fillModeNonSolid = VK_FALSE;
    // and the extension the driver does not have, on a copy of the create info
    VkDeviceCreateInfo copy = *ci;
    const char **names = calloc(ci->enabledExtensionCount + 1, sizeof *names);
    if (names && added_pipeline_library) {
        uint32_t k = 0;
        for (uint32_t i = 0; i < ci->enabledExtensionCount; i++)
            if (strcmp(ci->ppEnabledExtensionNames[i], VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME)) names[k++] = ci->ppEnabledExtensionNames[i];
        copy.enabledExtensionCount = k;
        copy.ppEnabledExtensionNames = names;
    }
    VkResult r = real_create_device(pd, &copy, alloc, dev);
    free(names);
    if (f) f->fillModeNonSolid = had;
    if (f2) f2->fillModeNonSolid = had2;
    return r;
}

// ---------------- DXVK's tiler path ----------------
// Apple GPUs render in tiles. DXVK has a path for tilers (render pass load/store ops kept and decided at the end of
// the pass, no submission in the middle of a pass) that it enables by driver: for Honeykrisp, the Mesa driver for
// Apple GPUs on Linux, but not KosmicKrisp, which DXVK 2.7.1 doesn't know. Metal's HUD showed a GPU-bound frame
// (33.7 ms GPU at 1600x900). KosmicKrisp's driver ID is reported to DXVK as Honeykrisp's, which also has render
// passes recorded straight into primary command buffers (both drivers emulate secondary ones on the CPU). DXVK
// 2.7.1 uses the driver ID for nothing else than these hints (DxvkDevice::getPerfHints).
static PFN_vkGetPhysicalDeviceProperties2 real_props2;
static void VKAPI_CALL props2(VkPhysicalDevice pd, VkPhysicalDeviceProperties2 *p) {
    real_props2(pd, p);
    for (VkBaseOutStructure *s = (VkBaseOutStructure *)p->pNext; s; s = s->pNext) {
        VkDriverId *id = NULL;
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES) id = &((VkPhysicalDeviceVulkan12Properties *)s)->driverID;
        else if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES) id = &((VkPhysicalDeviceDriverProperties *)s)->driverID;
        if (!id) continue;
        static int logged;
        if (*id == VK_DRIVER_ID_MESA_KOSMICKRISP) {
            *id = VK_DRIVER_ID_MESA_HONEYKRISP;
            if (!logged++) rt_log("[vulkan] KosmicKrisp reported to DXVK as Honeykrisp (its Apple GPU tiler path)\n");
        } else if (!logged++) rt_log("[vulkan] driver ID %d: left as is\n", (int)*id);
    }
}

// ---------------- pipeline compile times ----------------
// Without VK_EXT_graphics_pipeline_library DXVK compiles each new pipeline when a draw first needs it, on its
// command stream thread: the frame waits (KosmicKrisp: SPIR-V -> NIR -> MSL, then Metal's compiler). Every compile
// over 50 ms is logged, and totals every 500 pipelines, to tell those hitches apart from others.
static PFN_vkCreateGraphicsPipelines real_create_gfx;
static PFN_vkCreateComputePipelines real_create_compute;
static struct { uint64_t n, ns, slow, max_ns; } pl_stats;
static void pl_note(uint64_t t0, uint32_t count, const char *what) {
    uint64_t dt = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0;
    uint64_t n = __atomic_add_fetch(&pl_stats.n, count, __ATOMIC_RELAXED);
    uint64_t tot = __atomic_add_fetch(&pl_stats.ns, dt, __ATOMIC_RELAXED);
    uint64_t mx = __atomic_load_n(&pl_stats.max_ns, __ATOMIC_RELAXED);
    while (dt > mx && !__atomic_compare_exchange_n(&pl_stats.max_ns, &mx, dt, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    if (dt > 50000000ull) {
        uint64_t k = __atomic_add_fetch(&pl_stats.slow, 1, __ATOMIC_RELAXED);
        if (k <= 40 || k % 100 == 0) rt_log("[vulkan] %s pipeline compile: %llu ms (slow compile #%llu)\n", what, (unsigned long long)(dt / 1000000), (unsigned long long)k);
    }
    if (n / 500 != (n - count) / 500)
        rt_log("[vulkan] pipelines: %llu compiled, %.1f ms on average, slowest %llu ms, %llu over 50 ms\n", (unsigned long long)n,
               (double)tot / 1e6 / (double)n, (unsigned long long)(__atomic_load_n(&pl_stats.max_ns, __ATOMIC_RELAXED) / 1000000),
               (unsigned long long)__atomic_load_n(&pl_stats.slow, __ATOMIC_RELAXED));
}
static VkResult VKAPI_CALL create_gfx(VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *ci,
                                      const VkAllocationCallbacks *a, VkPipeline *out) {
    uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    VkResult r = real_create_gfx(d, pc, n, ci, a, out);
    pl_note(t0, n, "graphics");
    return r;
}
static VkResult VKAPI_CALL create_compute(VkDevice d, VkPipelineCache pc, uint32_t n, const VkComputePipelineCreateInfo *ci,
                                          const VkAllocationCallbacks *a, VkPipeline *out) {
    uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    VkResult r = real_create_compute(d, pc, n, ci, a, out);
    pl_note(t0, n, "compute");
    return r;
}

// ---------------- DXVK native (RT_DXVK_NATIVE builds) ----------------
// Native DXVK calls this file directly instead of the guest thunks of framework/runtime/vulkan.c, so what those do for
// the translated DXVK is done here: the Mesa environment before the driver loads, VK_SUBOPTIMAL_KHR reported as
// success (DXVK recreates its swapchain on anything else, every frame: the layer scales the image to the view
// anyway) and the RT_FPS counter. DXVK takes device functions from vkGetDeviceProcAddr, so that is hooked too.
#ifdef RT_DXVK_NATIVE
#include "game.h"
static PFN_vkAcquireNextImageKHR real_acquire;
static PFN_vkAcquireNextImage2KHR real_acquire2;
static PFN_vkQueuePresentKHR real_present;
static PFN_vkGetDeviceProcAddr real_gdpa;
static VkResult VKAPI_CALL acquire(VkDevice d, VkSwapchainKHR s, uint64_t t, VkSemaphore sem, VkFence f, uint32_t *i) {
    VkResult r = real_acquire(d, s, t, sem, f, i);
    return r == VK_SUBOPTIMAL_KHR ? VK_SUCCESS : r;
}
static VkResult VKAPI_CALL acquire2(VkDevice d, const VkAcquireNextImageInfoKHR *info, uint32_t *i) {
    VkResult r = real_acquire2(d, info, i);
    return r == VK_SUBOPTIMAL_KHR ? VK_SUCCESS : r;
}
static VkResult VKAPI_CALL present(VkQueue q, const VkPresentInfoKHR *pi) {
    VkResult r = real_present(q, pi);
    if (r == VK_SUBOPTIMAL_KHR) r = VK_SUCCESS;
    static uint64_t n;
    if (++n == 1 || n == 10 || n % 600 == 0 || r != VK_SUCCESS) rt_log("[vulkan] present #%llu -> %d\n", (unsigned long long)n, r);
    static int fps_on = -1; if (fps_on < 0) fps_on = getenv("RT_FPS") != NULL;
    if (fps_on) {   // as vulkan.c: frame rate and worst frame every 5 s
        static uint64_t t0, last, worst, frames;
        uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (!t0) t0 = last = now;
        if (now - last > worst) worst = now - last;
        last = now; frames++;
        if (now - t0 >= 5000000000ull) {
            rt_log("[fps] %.1f fps, avg %.2f ms, worst %.2f ms\n", frames * 1e9 / (now - t0), (now - t0) / 1e6 / frames, worst / 1e6);
            t0 = now; frames = 0; worst = 0;
        }
    }
    return r;
}
static PFN_vkVoidFunction device_hook(const char *name, PFN_vkVoidFunction f) {
    if (!f) return NULL;
    if (!strcmp(name, "vkAcquireNextImageKHR")) { real_acquire = (PFN_vkAcquireNextImageKHR)f; return (PFN_vkVoidFunction)acquire; }
    if (!strcmp(name, "vkAcquireNextImage2KHR")) { real_acquire2 = (PFN_vkAcquireNextImage2KHR)f; return (PFN_vkVoidFunction)acquire2; }
    if (!strcmp(name, "vkQueuePresentKHR")) { real_present = (PFN_vkQueuePresentKHR)f; return (PFN_vkVoidFunction)present; }
    if (!strcmp(name, "vkCreateGraphicsPipelines")) { real_create_gfx = (PFN_vkCreateGraphicsPipelines)f; return (PFN_vkVoidFunction)create_gfx; }
    if (!strcmp(name, "vkCreateComputePipelines")) { real_create_compute = (PFN_vkCreateComputePipelines)f; return (PFN_vkVoidFunction)create_compute; }
    return f;
}
static PFN_vkVoidFunction VKAPI_CALL gdpa(VkDevice d, const char *name) {
    return name ? device_hook(name, real_gdpa(d, name)) : NULL;
}
static void native_env(void) {
    // framework/runtime/vulkan.c's vk_open, which native DXVK never reaches: IEEE float semantics in vertex shaders
    // (patches/mesa/0001) and the Windows executable's name for driconf
    setenv("MESA_KK_VS_MATH_MODE", "safe", 0);
    if (!getenv("MESA_DRICONF_EXECUTABLE_OVERRIDE") && rt_game.exe) setenv("MESA_DRICONF_EXECUTABLE_OVERRIDE", rt_game.exe, 1);
}
#endif

__attribute__((visibility("default"), used))
PFN_vkVoidFunction vkGetInstanceProcAddr(VkInstance instance, const char *name) {
    if (!name) return NULL;
    if (!strcmp(name, "vkEnumerateInstanceLayerProperties")) return (PFN_vkVoidFunction)no_instance_layers;
    if (!strcmp(name, "vkEnumerateDeviceLayerProperties")) return (PFN_vkVoidFunction)no_device_layers;
    if (!icd_gipa) {
#ifdef RT_DXVK_NATIVE
        native_env();
#endif
        char exe[PATH_MAX], path[PATH_MAX]; uint32_t n = sizeof exe;
        if (_NSGetExecutablePath(exe, &n)) return NULL;
        char *slash = strrchr(exe, '/'); if (slash) *slash = 0;
        snprintf(path, sizeof path, "%s/Frameworks/libvulkan_kosmickrisp.dylib", exe);
        void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (!h) { rt_log("[vulkan] cannot load %s: %s\n", path, dlerror()); return NULL; }
        icd_gipa = (PFN_gipa)dlsym(h, "vk_icdGetInstanceProcAddr");
        if (!icd_gipa) { rt_log("[vulkan] %s has no vk_icdGetInstanceProcAddr\n", path); return NULL; }
        rt_log("[vulkan] KosmicKrisp ICD %s\n", path);
    }
    PFN_vkVoidFunction f = icd_gipa(instance, name);
    if (!f) return NULL;
    if (!strcmp(name, "vkGetPhysicalDeviceFeatures")) { real_features = (PFN_vkGetPhysicalDeviceFeatures)f; return (PFN_vkVoidFunction)features; }
    if (!strcmp(name, "vkGetPhysicalDeviceFeatures2") || !strcmp(name, "vkGetPhysicalDeviceFeatures2KHR")) {
        real_features2 = (PFN_vkGetPhysicalDeviceFeatures2)f; return (PFN_vkVoidFunction)features2;
    }
    if (!strcmp(name, "vkCreateDevice")) { real_create_device = (PFN_vkCreateDevice)f; return (PFN_vkVoidFunction)create_device; }
    if (!strcmp(name, "vkEnumerateDeviceExtensionProperties")) {
        real_device_extensions = (PFN_vkEnumerateDeviceExtensionProperties)f; return (PFN_vkVoidFunction)device_extensions;
    }
    if (!strcmp(name, "vkGetPhysicalDeviceProperties2") || !strcmp(name, "vkGetPhysicalDeviceProperties2KHR")) {
        real_props2 = (PFN_vkGetPhysicalDeviceProperties2)f; return (PFN_vkVoidFunction)props2;
    }
#ifdef RT_DXVK_NATIVE
    if (!strcmp(name, "vkGetDeviceProcAddr")) { real_gdpa = (PFN_vkGetDeviceProcAddr)f; return (PFN_vkVoidFunction)gdpa; }
    return device_hook(name, f);
#else
    if (!strcmp(name, "vkCreateGraphicsPipelines")) { real_create_gfx = (PFN_vkCreateGraphicsPipelines)f; return (PFN_vkVoidFunction)create_gfx; }
    if (!strcmp(name, "vkCreateComputePipelines")) { real_create_compute = (PFN_vkCreateComputePipelines)f; return (PFN_vkVoidFunction)create_compute; }
    return f;
#endif
}
