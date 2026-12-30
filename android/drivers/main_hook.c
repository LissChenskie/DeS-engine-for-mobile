/* Cut down from libadrenotools (BSD 2-Clause, LICENSE.libadrenotools): linked -z global into the namespace the Vulkan
 * loader is opened in, so the loader's own calls for its driver come here. */
#include "hook_impl.h"
__attribute__((visibility("default"))) void* android_dlopen_ext(const char* name, int flags, const android_dlextinfo* info)
{
    return des_hook_dlopen_ext(name, flags, info);
}
__attribute__((visibility("default"))) void* android_load_sphal_library(const char* name, int flags)
{
    return des_hook_sphal(name, flags);
}
