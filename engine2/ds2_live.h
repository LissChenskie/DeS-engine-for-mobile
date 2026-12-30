/* Engine 2 in the game. The front (ds2_front.h) runs where the old SPU program handled a draw, on the same device block, and puts
 * finished draws into a ring; one word in the GPU command stream marks each draw's place among the commands the old program still
 * writes (targets, clears, the end of the frame). The drawing thread takes the draw from the ring when it meets the mark. */
#ifndef DS2_LIVE_H
#define DS2_LIVE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define DS2_MARK 0x1FFCu              /* a method number the PS3's GPU does not have */

/* The SPU side. ls: its local store; cmd: 31 or 33, a draw; 32 or 34, only the state, the old code draws. 0: not switched on. */
int  ds2_live_on(void);
/* One of the small commands, e = the entry at guest address `at`: the bytes it takes in the queue, 0 = not one of them. */
uint32_t ds2_live_state(uint8_t* ls, const uint8_t* e, uint32_t at);
/* carried: guest address of what follows a command 32 or 34; 0: the old program emits that draw itself, only its state goes this way. */
#define DS2_CARRIED_LARGEST 32768u
/* What the queue's fast path may take itself: 1 draws that carry their vertices, 2 the others, 4 state. All by default. */
unsigned ds2_live_parts(void);
void ds2_live_draw(uint8_t* ls, uint32_t cmd, uint32_t carried);
void ds2_live_other_command(uint32_t cmd);        /* the old program is about to write registers of its own */
/* The drawing thread: the mark `value` was met. */
void ds2_live_take(uint32_t value);
#ifdef __cplusplus
}
#endif
#endif
