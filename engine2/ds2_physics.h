/* The physics step (Havok on the console): what it costs and what is in the world. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* The translated step tells where it is. `what` = the stage, r3 = its first argument; `end` = it is over. */
void ds2_physics_stage(int what, uint32_t r3, int end);
#ifdef __cplusplus
}
#endif
