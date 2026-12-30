/* Engine 2, the front (docs/ENGINE2.md): the game's 16-byte drawing commands in, GPU state and draws out.
 *
 * The game talks to its renderer much like to Direct3D 9: set a render state, a sampler state, a texture, a vertex stream,
 * constants, then draw. The SPU program that used to take these commands kept them in one block of memory ("the device") and
 * at each draw wrote out what had changed. The front keeps the same block, big-endian as the game sends it, at the same
 * offsets, so it can be compared with the old program's at any command. */
#ifndef DS2_FRONT_H
#define DS2_FRONT_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define DS2_DEVICE_BYTES 0x3140u
#define DS2_VERTEX_CONSTANTS 512u
#define DS2_FRAGMENT_CONSTANTS 128u

/* What a draw needs besides its vertices is described by registers of the PS3's GPU (NV4097 method numbers). They are the
 * front's output for as long as the old back end is behind it. */
#define DS2_REGS (0x2000u / 4u)

typedef struct { uint32_t address; uint8_t type, components, stride, main_memory; } ds2_attribute;
typedef struct {
    uint32_t primitive, first, count;       /* GPU primitive number; first vertex or index */
    uint32_t attributes;                    /* a bit for each attribute in use */
    ds2_attribute attribute[16];
    uint32_t index_address, carried;        /* carried: guest address of vertices that came with the command, or 0 */
    uint8_t  indexed, index_short, index_main_memory;
    uint32_t fragment_constants;            /* where in the fragment program's code, and what */
    struct { uint32_t at, value[4]; } fragment_constant[DS2_FRAGMENT_CONSTANTS];
} ds2_draw;

typedef struct ds2_front {
    uint32_t carried;                       /* where the drawing side finds what a command carries (offset in main memory); 0: such draws give state only */
    uint8_t* dev;                     /* the device block, DS2_DEVICE_BYTES */
    uint32_t reg[DS2_REGS];
    uint8_t  known[DS2_REGS];         /* reg[i] has been given out once */
    uint8_t  vertex_program[16], given_constant[256][16], constants_given, constants_dirty, vertex_code_new, constant_changed[DS2_VERTEX_CONSTANTS];
    uint32_t vertex_code, vertex_instructions, fragment_code;
    uint32_t vertex_constant[DS2_VERTEX_CONSTANTS][4];
    uint32_t dirty;                   /* groups of state to look at before the next draw */
    void   (*out)(void* user, uint32_t method, uint32_t value);     /* a register changed */
    void   (*draw)(void* user, const ds2_draw* d);
    void*    user;
    const uint8_t* (*mem)(void* user, uint32_t ea, uint32_t bytes); /* guest memory */
} ds2_front;

enum { DS2_ALPHA_BLEND = 1, DS2_DEPTH_STENCIL = 2, DS2_RASTER = 4, DS2_MISC = 8, DS2_ALL_STATE = 15, DS2_VIEWPORT = 16, DS2_TEXTURES = 32, DS2_VERTEX_TEXTURES = 64 };

static inline uint32_t ds2_be32(const void* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline uint32_t ds2_dev(const ds2_front* f, uint32_t at) { return ds2_be32(f->dev + at); }

/* Gives a register out if its value is new. */
static inline void ds2_put(ds2_front* f, uint32_t method, uint32_t v)
{
    const uint32_t i = method >> 2;
    if (f->known[i] && f->reg[i] == v) return;
    f->known[i] = 1;
    f->reg[i] = v;
    f->out(f->user, method, v);
}

/* One command. `at` is its guest address: some carry their data in the entries behind them. Returns the bytes used, 0 for a
 * command the front does not know yet. */
uint32_t ds2_state_command(ds2_front* f, const uint8_t e[16], uint32_t at);
/* A draw without carrying it out: the state given out, d filled in. ds2_draw_command does this and calls f->draw. */
uint32_t ds2_prepare(ds2_front* f, ds2_draw* d, const uint8_t e[16]);
uint32_t ds2_draw_command(ds2_front* f, const uint8_t e[16], uint32_t at);
/* Gives out the registers of the groups marked dirty. */
void ds2_flush_state(ds2_front* f);
void ds2_flush_textures(ds2_front* f);
void ds2_flush_vertex_program(ds2_front* f);
void ds2_flush_fragment_program(ds2_front* f, ds2_draw* d);
void ds2_flush_vertex_textures(ds2_front* f);
#endif
