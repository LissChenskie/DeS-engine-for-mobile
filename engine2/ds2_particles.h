/* Particles ("billboard clusters") without the SPU: replaces the programs spu_0004 and spu_0005, SpursTaskFXClusterDraw.
 * The task's argument is a list of clusters; each is drawn from the game's memory straight into its vertex buffer. */
#ifndef DS2_PARTICLES_H
#define DS2_PARTICLES_H
#include <stdint.h>
#define DS2_CLUSTER_PARTICLES 300u
/* What one task draws, read out of its 112-byte argument. */
typedef struct ds2_particles {
    uint8_t* mem;            /* guest memory */
    uint32_t clusters;       /* how many */
    uint32_t list;           /* address of the 32-byte records */
    uint32_t lights;         /* address of 64 lights of 64 bytes, or 0 */
    float    camera[4][4];
    uint32_t task;           /* a number of its own: curves read for it are good until the next */
    int      placed;         /* spu_0004: positions are the world's already */
} ds2_particles;
void ds2_particles_open(ds2_particles* p, uint8_t* mem, uint32_t argument, int placed);
/* About how many particles cluster n holds: the work it is. */
uint32_t ds2_particles_weight(const ds2_particles* p, uint32_t n);
/* Clusters do not depend on each other: any thread may draw any of them, each once. Returns the particles drawn. */
unsigned ds2_particles_cluster(const ds2_particles* p, uint32_t n);
/* The same cluster as a job for the video chip (ds2_particles.comp): at most `room` words to `to`, offsets in it counted from
 * `base`. The attributes of the draw (word 112 on) are left to who draws. Turns the particles, as the call above does; draws
 * nothing. Returns the words written, 0: nothing to draw or no room. */
typedef struct { uint32_t out, count, lit; } ds2_particles_drawn;      /* guest address of the vertices, particles, five vertices each */
#define DS2_JOB_ATTRS 112u
#define DS2_JOB_HEAD  128u
uint32_t ds2_particles_job(const ds2_particles* p, uint32_t n, uint32_t* to, uint32_t room, uint32_t base, ds2_particles_drawn* what);
/* A job built for base 0 moved to where it lies: its offsets counted from `base`. */
void ds2_particles_job_at(uint32_t* job, uint32_t base);
/* Where cluster n's vertices go and how many particles it has, without drawing. 0: nothing to draw. */
int ds2_particles_what(const ds2_particles* p, uint32_t n, ds2_particles_drawn* what);
#endif
