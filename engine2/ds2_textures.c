/* Engine 2: textures and samplers. See ds2_front.h.
 *
 * Texture i is 32 bytes at 0xF0 + 32 i: byte 4 format, 5 mip levels, 6 dimension, 7 cube map; word 8 the remap; halfwords 0xC width,
 * 0xE height, 0x10 depth; byte 0x12 where it lies; word 0x14 pitch, 0x18 offset. Sampler i is 24 words at 0x29B0 + 96 i, numbered
 * about like Direct3D 9's sampler states. Units 16 to 19 are the vertex program's. */
#include "ds2_front.h"

enum { S_WRAP_U, S_WRAP_V, S_WRAP_W, S_BORDER, S_MAG, S_MIN, S_MIP, S_BIAS, S_MIN_LOD, S_MAX_LOD, S_ANISO, S_DEPTH_FUNC = 20, S_GAMMA = 21 };

static const uint8_t s_wrap[8] = { 1, 2, 5, 4, 3, 0, 0, 0 };
static const uint8_t s_filter[8] = { 1, 1, 2, 2, 3, 3, 6, 6 };
static const uint8_t s_aniso[16] = { 0, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 7, 7 };

void ds2_flush_textures(ds2_front* f)
{
    for (uint32_t i = 0; i < 16; i++) {
        const uint8_t* const t = f->dev + 0xF0 + 32 * i;
        const uint32_t s = 0x29B0u + 96u * i, r = 0x1A00u + 32u * i;
#define SMP(n) ds2_dev(f, s + 4u * (n))
        const uint32_t there = ds2_be32(t + 0x10) != 0;
        ds2_put(f, r + 0x08, s_wrap[SMP(S_WRAP_U) & 7] | (uint32_t)s_wrap[SMP(S_WRAP_V) & 7] << 8 | (uint32_t)s_wrap[SMP(S_WRAP_W) & 7] << 16 |
                             SMP(S_GAMMA) << 20 | SMP(S_DEPTH_FUNC) << 28);
        ds2_put(f, r + 0x14, (SMP(S_BIAS) << 8 & 0xFFFFu) | 0x2000u | (uint32_t)s_filter[(SMP(S_MIN) + (t[5] != 1 ? 4u : 0u)) & 7] << 16 |
                             (uint32_t)s_filter[SMP(S_MAG) & 7] << 24);
        ds2_put(f, r + 0x0C, (uint32_t)s_aniso[(SMP(S_ANISO) - 1u) & 15u] << 4 | (SMP(S_MAX_LOD) << 8 & 0xFFFFu) << 7 | SMP(S_MIN_LOD) << 27 | there << 31);
        ds2_put(f, r + 0x1C, SMP(S_BORDER));
        if (!there) continue;
        ds2_put(f, r + 0x00, ds2_be32(t + 0x18));
        ds2_put(f, r + 0x04, (t[0x12] + 1u) | (uint32_t)t[7] << 2 | 8u | (uint32_t)t[6] << 4 | (uint32_t)t[4] << 8 | (uint32_t)t[5] << 16);
        ds2_put(f, r + 0x18, ds2_be32(t + 0x0C));
        ds2_put(f, 0x1840u + 4u * i, (ds2_be32(t + 0x10) >> 16) << 20 | ds2_be32(t + 0x14));
        ds2_put(f, r + 0x10, ds2_be32(t + 0x08));
    }
}

void ds2_flush_vertex_textures(ds2_front* f)
{
    for (uint32_t i = 0; i < 4; i++) {
        const uint8_t* const t = f->dev + 0xF0 + 32 * (16 + i);
        const uint32_t s = 0x29B0u + 96u * (16 + i), r = 0x900u + 32u * i;
        const uint32_t there = ds2_be32(t + 0x10) != 0;
        ds2_put(f, r + 0x08, s_wrap[SMP(S_WRAP_U) & 7] | (uint32_t)s_wrap[SMP(S_WRAP_V) & 7] << 8);
        ds2_put(f, r + 0x14, SMP(S_BIAS) << 8 & 0xFFFFu);
        ds2_put(f, r + 0x0C, (SMP(S_MAX_LOD) << 8 & 0xFFFFu) << 7 | SMP(S_MIN_LOD) << 27 | there << 31);
        ds2_put(f, r + 0x1C, SMP(S_BORDER));
        if (!there) continue;
        ds2_put(f, r + 0x00, ds2_be32(t + 0x18));
        ds2_put(f, r + 0x04, (t[0x12] + 1u) | (uint32_t)t[6] << 4 | (uint32_t)t[4] << 8 | (uint32_t)t[5] << 16);
        ds2_put(f, r + 0x10, ds2_be32(t + 0x14));
        ds2_put(f, r + 0x18, ds2_be32(t + 0x0C));
    }
}
