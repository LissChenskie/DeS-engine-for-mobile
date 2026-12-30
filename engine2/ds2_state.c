/* Engine 2: render state. See ds2_front.h. Offsets are the device block's; the names are what the values turned out to mean. */
#include "ds2_front.h"

/* The render states are an array of words, command 7 writes one of them by number. */
#define RS_BASE 0x2850u
enum {
    RS_CULL = 0x2850, RS_FILL = 0x2854, RS_SHADE = 0x2858, RS_ALPHA_TEST = 0x285C, RS_ALPHA_REF = 0x2860, RS_ALPHA_FUNC = 0x2864,
    RS_DEPTH_TEST = 0x2868, RS_DEPTH_FUNC = 0x286C, RS_DEPTH_WRITE = 0x2870,
    RS_STENCIL = 0x2874, RS_STENCIL_TWO_SIDED = 0x2878, RS_STENCIL_FUNC = 0x287C, RS_STENCIL_MASK = 0x2888, RS_STENCIL_OP = 0x288C,
    RS_BACK_FUNC = 0x2898, RS_BACK_MASK = 0x28A4, RS_BACK_OP = 0x28A8,
    RS_BLEND = 0x28B4, RS_BLEND_SEPARATE = 0x28B8, RS_BLEND_EQ = 0x28BC, RS_BLEND_COLOR = 0x28C0, RS_SRC = 0x28C4, RS_DST = 0x28C8,
    RS_SRC_ALPHA = 0x28CC, RS_DST_ALPHA = 0x28D0, RS_BLEND_EQ_ALPHA = 0x28D4,
    RS_CLIP_PLANES = 0x28F4, RS_POINT_SIZE = 0x28F8, RS_COVERAGE = 0x2918, RS_RESTART = 0x2920, RS_RESTART_INDEX = 0x2924,
    RS_COLOR_MASK = 0x2934, RS_SAMPLE = 0x296C, RS_BOUNDS_MIN = 0x299C, RS_BOUNDS_MAX = 0x29A8, RS_BOUNDS = 0x29AC
};

#define put ds2_put

static uint32_t blend_factor(uint32_t i)
{
    static const uint16_t t[16] = { 0, 1, 0x300, 0x301, 0x302, 0x303, 0x304, 0x305, 0x306, 0x307, 0x308, 0x8001, 0x8002, 0x8003, 0x8004, 0 };
    return t[i & 15u];
}
static uint32_t blend_equation(uint32_t i)
{
    static const uint16_t t[8] = { 0x8006, 0x800A, 0x800B, 0x8007, 0x8008, 0, 0, 0 };
    return t[i & 7u];
}
static uint32_t stencil_op(uint32_t i)
{
    static const uint16_t t[8] = { 0x1E00, 0, 0x1E01, 0x150A, 0x1E02, 0x1E03, 0x8507, 0x8508 };
    return t[i & 7u];
}

static void alpha_blend(ds2_front* f)
{
    const uint32_t test = ds2_dev(f, RS_ALPHA_TEST), blend = ds2_dev(f, RS_BLEND);
    put(f, 0x304, test);
    if (test) {
        put(f, 0x308, ds2_dev(f, RS_ALPHA_FUNC) + 0x200u);
        put(f, 0x30C, ds2_dev(f, RS_ALPHA_REF));
    }
    put(f, 0x310, blend);
    put(f, 0x36C, blend << 1 | blend << 2 | blend << 3);     /* the other three targets */
    if (!blend) return;
    const int own = ds2_dev(f, RS_BLEND_SEPARATE) != 0;
    put(f, 0x314, blend_factor(ds2_dev(f, RS_SRC)) | blend_factor(ds2_dev(f, own ? RS_SRC_ALPHA : RS_SRC)) << 16);
    put(f, 0x318, blend_factor(ds2_dev(f, RS_DST)) | blend_factor(ds2_dev(f, own ? RS_DST_ALPHA : RS_DST)) << 16);
    const uint32_t c = ds2_dev(f, RS_BLEND_COLOR);
    put(f, 0x31C, c << 24 | c >> 8);                          /* RGBA -> ARGB */
    put(f, 0x37C, 0);
    put(f, 0x320, blend_equation(ds2_dev(f, RS_BLEND_EQ)) | blend_equation(ds2_dev(f, RS_BLEND_EQ_ALPHA)) << 16);
}

static void depth_stencil(ds2_front* f)
{
    const uint32_t depth = ds2_dev(f, RS_DEPTH_TEST) & 1u, stencil = ds2_dev(f, RS_STENCIL), two = ds2_dev(f, RS_STENCIL_TWO_SIDED);
    put(f, 0xA74, depth);
    if (depth) {
        put(f, 0xA70, ds2_dev(f, RS_DEPTH_WRITE));
        put(f, 0xA6C, ds2_dev(f, RS_DEPTH_FUNC) + 0x200u);
    }
    put(f, 0x328, stencil);
    if (stencil) {
        put(f, 0x348, two);
        put(f, 0x330, ds2_dev(f, RS_STENCIL_FUNC) + 0x200u);
        put(f, 0x334, ds2_dev(f, RS_STENCIL_FUNC + 4));
        put(f, 0x338, ds2_dev(f, RS_STENCIL_FUNC + 8));
        for (uint32_t i = 0; i < 3; i++) put(f, 0x33C + 4 * i, stencil_op(ds2_dev(f, RS_STENCIL_OP + 4 * i)));
        put(f, 0x32C, ds2_dev(f, RS_STENCIL_MASK));
    }
    if (two) {
        put(f, 0x350, ds2_dev(f, RS_BACK_FUNC) + 0x200u);
        put(f, 0x354, ds2_dev(f, RS_BACK_FUNC + 4));
        put(f, 0x358, ds2_dev(f, RS_BACK_FUNC + 8));
        for (uint32_t i = 0; i < 3; i++) put(f, 0x35C + 4 * i, stencil_op(ds2_dev(f, RS_BACK_OP + 4 * i)));
        put(f, 0x34C, ds2_dev(f, RS_BACK_MASK));
    }
}

static void misc(ds2_front* f)
{
    put(f, 0x368, ds2_dev(f, RS_SHADE) + 0x1D00u);
    const uint32_t size = ds2_dev(f, RS_POINT_SIZE);
    put(f, 0x1EE4, size);
    put(f, 0x1EE8, size | 0x100u);
    const uint32_t bounds = ds2_dev(f, RS_BOUNDS);
    put(f, 0x380, bounds);
    if (bounds) {
        put(f, 0x384, ds2_dev(f, RS_BOUNDS_MAX));             /* as the old program orders them */
        put(f, 0x388, ds2_dev(f, RS_BOUNDS_MIN));
    }
}

static void raster(ds2_front* f)
{
    const uint32_t cull = ds2_dev(f, RS_CULL), fill = ds2_dev(f, RS_FILL) + 0x1B00u, planes = ds2_dev(f, RS_CLIP_PLANES);
    put(f, 0x183C, cull != 0);
    if (cull) put(f, 0x1830, (cull + 0x404u) & ~2u);
    put(f, 0x1828, fill);
    put(f, 0x182C, fill);
    uint32_t p = 0;
    for (uint32_t i = 0; i < 6; i++) p |= (planes >> i & 1u) << (4 * i + 1);
    put(f, 0x1478, p);
    const uint32_t restart = ds2_dev(f, RS_RESTART);
    put(f, 0x1DAC, restart);
    if (restart) put(f, 0x1DB0, ds2_dev(f, RS_RESTART_INDEX));
    put(f, 0x1D7C, ds2_dev(f, RS_SAMPLE) << 4 | ds2_dev(f, RS_COVERAGE) | 0xFFFF0000u);
    const uint32_t m = ds2_dev(f, RS_COLOR_MASK);             /* bits: red, green, blue, alpha */
    put(f, 0x324, (m & 1u) << 16 | (m & 2u) << 7 | (m & 4u) >> 2 | (m & 8u) << 21);
    const uint32_t n = (m & 7u) << 1 | (m & 8u) >> 3;
    put(f, 0x370, n << 4 | n << 8 | n << 12);
}

void ds2_flush_state(ds2_front* f)
{
    const uint32_t d = f->dirty;
    if (!(d & (DS2_ALL_STATE | DS2_TEXTURES | DS2_VERTEX_TEXTURES))) return;
    f->dirty = d & ~(uint32_t)(DS2_ALL_STATE | DS2_TEXTURES | DS2_VERTEX_TEXTURES);
    if (d & DS2_ALPHA_BLEND) alpha_blend(f);
    if (d & DS2_DEPTH_STENCIL) depth_stencil(f);
    if (d & DS2_RASTER) raster(f);
    if (d & DS2_MISC) misc(f);
    if (d & DS2_TEXTURES) ds2_flush_textures(f);
    if (d & DS2_VERTEX_TEXTURES) ds2_flush_vertex_textures(f);
}

static int copy_in(ds2_front* f, uint32_t to, uint32_t ea, uint32_t n)
{
    const uint8_t* p = f->mem(f->user, ea, n);
    if (!p || to > DS2_DEVICE_BYTES || n > DS2_DEVICE_BYTES - to) return 0;
    memcpy(f->dev + to, p, n);
    return 1;
}

/* A new target is drawn to in full: viewport and scissor from its size at `size`. */
static void whole_target(ds2_front* f, uint32_t size)
{
    uint8_t* const d = f->dev;
    memset(d + 0x50, 0, 4);
    memcpy(d + 0x54, d + size, 4);
    memset(d + 0x60, 0, 16);
    memcpy(d + 0x6A, d + size, 2);
    memcpy(d + 0x6E, d + size + 2, 2);
}

/* Which group a render state belongs to: the table the old program carried at 0x12D60. */
static const uint8_t s_group[88] = {
    4,4,8,1,1,1,2,2,2,2,2,2,2,2,2,2, 2,2,2,2,2,2,2,2,2,1,1,1,1,1,1,1, 1,1,0,0,0,0,0,0,0,4,8,0,0,0,0,0,
    0,0,4,0,4,4,0,0,0,4,4,4,4,0,0,0, 0,0,0,0,0,0,0,4,0,0,0,0,0,0,0,0, 0,0,0,8,8,8,0,0
};

uint32_t ds2_state_command(ds2_front* f, const uint8_t e[16], uint32_t at)
{
    const uint32_t cmd = e[3], a = ds2_be32(e + 4), b = ds2_be32(e + 8), c = ds2_be32(e + 12), n = ds2_be32(e) >> 8;
    switch (cmd) {
    case 7:                                                    /* render state a = b */
        if (RS_BASE + 4u * a + 4u > DS2_DEVICE_BYTES) return 0;
        memcpy(f->dev + RS_BASE + 4u * a, e + 8, 4);
        if (a < sizeof s_group) f->dirty |= s_group[a];
        return 16;
    case 8: {                                                  /* sampler a, state b = c */
        const uint32_t to = 0x29B0u + 4u * (24u * a + b);
        if (a > 19u || to + 4u > DS2_DEVICE_BYTES) return 0;
        memcpy(f->dev + to, e + 12, 4);
        f->dirty |= a < 16u ? DS2_TEXTURES : DS2_VERTEX_TEXTURES;
        return 16; }
    case 9:  f->dirty |= DS2_VIEWPORT; return copy_in(f, 0x50, at + 16u, 16) ? 32 : 0;   /* the viewport, in the entry behind this one */
    case 10: f->dirty |= a < 16u ? DS2_TEXTURES : DS2_VERTEX_TEXTURES;
        return a < 20u && copy_in(f, 0xF0u + 32u * a, b, 32) ? 16 : 0;       /* texture a, its description at b */
    case 11: return copy_in(f, 0x27D0, a, 128) ? 16 : 0;       /* the vertex layout */
    case 12: {                                                 /* vertex stream */
        const uint32_t to = 0x370u + 16u * e[1];
        memcpy(f->dev + to, e + 8, 4);
        memcpy(f->dev + to + 4, e + 12, 4);
        memcpy(f->dev + to + 8, e + 6, 2);
        f->dev[to + 10] = 0; f->dev[to + 11] = e[2];
        return 16; }
    case 13: return copy_in(f, 0x470, a, 16) ? 16 : 0;         /* indices */
    case 17: return copy_in(f, 0x480, a, 32) ? 16 : 0;         /* the vertex program */
    case 18: return copy_in(f, 0x4A0, a, 48) ? 16 : 0;         /* the fragment program */
    case 16: {                                                 /* scissor: four halfwords */
        static const uint8_t from[4] = { 4, 6, 8, 10 };
        for (uint32_t i = 0; i < 4; i++) {
            f->dev[0x60 + 4 * i] = f->dev[0x61 + 4 * i] = 0;
            memcpy(f->dev + 0x62 + 4 * i, e + from[i], 2);
        }
        f->dirty |= DS2_VIEWPORT;
        return 16; }
    case 14:                                                   /* colour target a, described at b */
        if (a > 3u || !copy_in(f, 16u * a, b, 16)) return 0;
        if (a == 0) {
            if (ds2_dev(f, 8)) whole_target(f, 0x04);
            else if (ds2_dev(f, 0x48)) whole_target(f, 0x44);
        }
        f->dirty |= DS2_VIEWPORT;
        return 16;
    case 15:                                                   /* depth target */
        if (!copy_in(f, 0x40, a, 16)) return 0;
        if (!ds2_dev(f, 8) && ds2_dev(f, 0x48)) whole_target(f, 0x44);
        f->dirty |= DS2_VIEWPORT;
        return 16;
    case 19: return copy_in(f, 0x4D0u + 16u * a, at + 16u, n) ? 16u + n : 0;      /* vertex constants from a on */
    case 5:                                                    /* two flags the game sets and clears around a pass */
        if (a <= 1u) {
            const uint32_t v = ds2_dev(f, 0x3134) | (a ? 2u : 1u), be = __builtin_bswap32(v);
            memcpy(f->dev + 0x3134, &be, 4);
        }
        return 16;
    case 6: {
        const uint32_t be = __builtin_bswap32(ds2_dev(f, 0x3134) & ~3u);
        memcpy(f->dev + 0x3134, &be, 4);
        return 16; }
    case 20: memcpy(f->dev + 0x3130, e + 4, 4); return 16;
    case 23: return 16;                                        /* nothing */
    case 21: return copy_in(f, 0x14D0u + 16u * a, at + 16u, n) ? 16u + n : 0;     /* fragment constants */
    default: (void)c; return 0;
    }
}
