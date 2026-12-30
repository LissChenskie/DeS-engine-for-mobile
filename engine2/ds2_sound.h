/* The voices of the sound synthesizer (the console's program spu_0010, "synth2"): 32 voices of one group into a mix. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* `mem` = the game's memory, `store` = the program's 256 KB, `group` = the group's place in it, `count` samples.
 * 1 = done, the mix stands at group + 3072; 0 = not done, nothing changed. */
int ds2_sound_group(const uint8_t* mem, uint8_t* store, uint32_t group, uint32_t count);
#ifdef __cplusplus
}
#endif
