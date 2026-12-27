/* The Vulkan functions ggml-vulkan takes from the loader by name, from the loader opened at run
 * time (vkload.h). The build renames each to tapes_<name>, here and in ggml-vulkan
 * (TAPES_VK_DIRECT in CMakeLists.txt). */
#include "vkload.h"

#include <stddef.h>
#include <vulkan/vulkan.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

/* Everything here is set while ggml sets up its backends: once per process, from one thread
 * (behind a C++ static), before any other Vulkan function can be called. */
static int allowed = 1, tried;
static PFN_vkGetInstanceProcAddr real_gipa;
static PFN_vkGetDeviceProcAddr real_gdpa;
static PFN_vkGetPhysicalDeviceFeatures2 real_features2;
static PFN_vkCmdCopyBuffer real_copy;

void vkload_allow(int on)
{
    if (!tried) allowed = on != 0;
}

int vkload_opened(void) { return real_gipa != NULL; }

typedef void (*any_fn)(void);

static void open_loader(void)
{
    tried = 1;
    if (!allowed) return;
#ifdef _WIN32
    /* the loader comes with every graphics driver, in System32; not looked for beside the program */
    HMODULE h = LoadLibraryExW(L"vulkan-1.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
#define FIND(name) (h ? (any_fn)GetProcAddress(h, name) : NULL)
#else
    void *h = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    any_fn f;
    /* POSIX: dlsym's data pointer holds the function's address */
#define FIND(name) (h ? (*(void **)&f = dlsym(h, name), f) : NULL)
#endif
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)FIND("vkGetInstanceProcAddr");
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)FIND("vkGetDeviceProcAddr");
    PFN_vkGetPhysicalDeviceFeatures2 features2 = (PFN_vkGetPhysicalDeviceFeatures2)FIND("vkGetPhysicalDeviceFeatures2");
    PFN_vkCmdCopyBuffer copy = (PFN_vkCmdCopyBuffer)FIND("vkCmdCopyBuffer");
#undef FIND
    if (!gipa || !gdpa || !features2 || !copy) {
        /* not there, or too old (vkGetPhysicalDeviceFeatures2 is Vulkan 1.1; ggml needs 1.2) */
#ifdef _WIN32
        if (h) FreeLibrary(h);
#else
        if (h) dlclose(h);
#endif
        return;
    }
    real_gdpa = gdpa;
    real_features2 = features2;
    real_copy = copy;
    real_gipa = gipa;
}

/* Without the loader this answers NULL for everything, which ggml takes as no Vulkan: the
 * others are only called on a device it opened through this one. */
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char *name)
{
    if (!tried) open_loader();
    return real_gipa ? real_gipa(instance, name) : NULL;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char *name)
{
    return real_gdpa ? real_gdpa(device, name) : NULL;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures2(VkPhysicalDevice dev, VkPhysicalDeviceFeatures2 *features)
{
    if (real_features2) real_features2(dev, features);
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyBuffer(VkCommandBuffer cmd, VkBuffer src, VkBuffer dst, uint32_t n,
                                           const VkBufferCopy *regions)
{
    if (real_copy) real_copy(cmd, src, dst, n, regions);
}
