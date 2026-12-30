/* Cut down from libadrenotools (BSD 2-Clause, LICENSE.libadrenotools): when the Vulkan loader opens vulkan.<chip>.so, it
 * gets the driver chosen in the launcher; every other library is opened as asked, and a driver that does not open gives
 * way to the phone's own. */
#include <android/log.h>
#include <dlfcn.h>
#include <string.h>
#include "hook_impl.h"
#include "linkernsbypass/android_linker_ns.h"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "DeS-driver", __VA_ARGS__)
#define SHOWN extern "C" __attribute__((visibility("default")))

static const des_hook_param* s_p;
SHOWN void des_hook_init(const des_hook_param* p) { s_p = p; }

static void* open_driver(android_namespace_t* parent, const android_dlextinfo* info, int flags)
{
    auto* ns = android_create_namespace("des-vk-driver", s_p->driver_dir, s_p->hook_dir, ANDROID_NAMESPACE_TYPE_SHARED,
                                        nullptr, parent);
    if (!ns) { LOGI("no namespace for the driver: %s", dlerror()); return nullptr; }
    android_link_namespaces(ns, nullptr, "libandroid.so");
    android_dlextinfo x{};
    if (info) x = *info;
    x.flags |= ANDROID_DLEXT_USE_NAMESPACE;
    x.library_namespace = ns;
    void* h = android_dlopen_ext(s_p->driver_name, flags, &x);
    if (h) LOGI("driver %s%s opened", s_p->driver_dir, s_p->driver_name);
    else LOGI("driver %s%s: %s", s_p->driver_dir, s_p->driver_name, dlerror());
    return h;
}

SHOWN void* des_hook_dlopen_ext(const char* name, int flags, const android_dlextinfo* info)
{
    if (s_p && name && strstr(name, "vulkan.") && info && (info->flags & ANDROID_DLEXT_USE_NAMESPACE) && info->library_namespace)
        if (void* h = open_driver(info->library_namespace, info, flags)) return h;
    return android_dlopen_ext(name, flags, info);
}

SHOWN void* des_hook_sphal(const char* name, int flags)
{
    auto* sphal = android_get_exported_namespace("sphal");
    if (!sphal) sphal = android_get_exported_namespace("vendor");
    if (!sphal) return nullptr;
    if (s_p && name && strstr(name, "vulkan."))
        if (void* h = open_driver(sphal, nullptr, flags)) return h;
    android_dlextinfo x{};
    x.flags = ANDROID_DLEXT_USE_NAMESPACE;
    x.library_namespace = sphal;
    return android_dlopen_ext(name, flags, &x);
}
