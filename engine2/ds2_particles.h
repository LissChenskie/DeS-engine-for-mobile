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
#endif
