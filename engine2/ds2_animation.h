/* The skeletons' animation without the SPU: replaces the work of the program spu_0009 (Havok's hkaSpu, "sample" and
 * "sample/combine" jobs). The job is read as the game wrote it, everything it points to is used where it lies. */
#ifndef DS2_ANIMATION_H
#define DS2_ANIMATION_H
#include <stdint.h>
/* Both return 0, having written nothing, when the job holds something that is not rewritten: then the old program has to run. */
int ds2_animation_combine(uint8_t* mem, const uint8_t* job);   /* several animations with weights -> one pose */
int ds2_animation_sample(uint8_t* mem, const uint8_t* job);    /* animations, each to a pose of its own */
/* Frames taken from those already unpacked, and frames unpacked. */
void ds2_animation_kept(uint32_t out[2]);
#endif
