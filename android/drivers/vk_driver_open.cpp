/* Opens the system's Vulkan loader with the driver chosen in the launcher (README.md). Cut down from libadrenotools
 * (BSD 2-Clause, LICENSE.libadrenotools). DeSActivity sets the variables; without them there is nothing to do. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <string>
#include "hook_impl.h"
#include "linkernsbypass/android_linker_ns.h"

extern "C" void* des_vk_driver_open(void)
{
    const char* dir = getenv("DES_VK_DRIVER_DIR");      /* ends with a slash */
    const char* hooks = getenv("DES_VK_HOOK_DIR");      /* <apk>!/lib/arm64-v8a */
    if (!dir || !*dir || !hooks || !*hooks) return nullptr;
    static std::string s_dir, s_hooks;
    const char* const named = getenv("DES_VK_DRIVER_LIB");  /* the library of a package the player brought */
    static std::string s_so = named && *named && !strchr(named, '/') ? named : "libvulkan_panfrost.so";
    const char* const so = s_so.c_str();
    s_dir = dir; s_hooks = hooks;
    const char* why = nullptr;
    void* lib = nullptr;
    do {
        if (access((s_dir + so).c_str(), R_OK) != 0) { why = "no driver file"; break; }
        if (!linkernsbypass_load_status()) { why = "the linker's namespaces are out of reach"; break; }
        auto* ns = android_create_namespace("des-libvulkan", s_hooks.c_str(), nullptr, ANDROID_NAMESPACE_TYPE_SHARED, nullptr, nullptr);
        if (!ns || !linkernsbypass_link_namespace_to_default_all_libs(ns)) { why = "no namespace"; break; }
        void* impl = linkernsbypass_namespace_dlopen("libhook_impl.so", RTLD_NOW, ns);
        if (!impl) { why = dlerror(); break; }
        auto init = (void (*)(const des_hook_param*))dlsym(impl, "des_hook_init");
        if (!init) { why = "no des_hook_init"; break; }
        static des_hook_param p;
        p = { s_hooks.c_str(), s_dir.c_str(), so };
        init(&p);
        if (!linkernsbypass_namespace_dlopen("libmain_hook.so", RTLD_GLOBAL, ns)) { why = dlerror(); break; }
        lib = linkernsbypass_namespace_dlopen_unique("/system/lib64/libvulkan.so", nullptr, RTLD_NOW | RTLD_LOCAL, ns);
        if (!lib) why = dlerror();
    } while (0);
    if (lib) fprintf(stderr, "[driver] Vulkan loader opened for %s%s\n", s_dir.c_str(), so);
    else fprintf(stderr, "[driver] %s not used: %s; the phone's own driver instead\n", s_dir.c_str(), why ? why : "?");
    return lib;
}

/* The picture is there: the driver may be used again (DeSActivity's mark). */
extern "C" void des_vk_driver_works(void)
{
    const char* m = getenv("DES_VK_DRIVER_MARK");
    if (m && *m && unlink(m) == 0) fprintf(stderr, "[driver] picture reached, the driver is kept\n");
}
