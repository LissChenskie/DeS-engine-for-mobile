/* Cut down from libadrenotools (BSD 2-Clause, LICENSE.libadrenotools). */
#pragma once
#include <android/dlext.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { const char *hook_dir, *driver_dir, *driver_name; } des_hook_param;
void des_hook_init(const des_hook_param* p);
void* des_hook_dlopen_ext(const char* name, int flags, const android_dlextinfo* info);
void* des_hook_sphal(const char* name, int flags);
#ifdef __cplusplus
}
#endif
