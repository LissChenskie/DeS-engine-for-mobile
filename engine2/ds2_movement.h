/* The step of the particles' movement (the console's program spu_0003): speed, wind, weight, air resistance and the
 * box around each group. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* `mem` = the game's memory; `list` = the first entry, `count` entries; `wind` = four big-endian floats.
 * 1 = every group moved; 0 = something this code does not know, and nothing was changed. */
int ds2_movement(uint8_t* mem, uint32_t list, uint32_t count, const uint8_t* wind);
#ifdef __cplusplus
}
#endif
