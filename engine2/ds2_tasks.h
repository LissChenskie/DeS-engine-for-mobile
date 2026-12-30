/* The game's SPU tasks that have a native replacement. DES_NATIVE_TASKS=0: none, 1 particles, 2 animation, 4 movement, 8 sound (default: all there are). */
#ifndef DS2_TASKS_H
#define DS2_TASKS_H
#include <stdint.h>
/* Does the work of one task: image = the program's number in port/spu, argument = the address the game passed.
 * 1: done, the caller only ends the task. 0: there is no replacement, run the program. */
int ds2_task(uint8_t* mem, int image, uint32_t argument);
#endif
