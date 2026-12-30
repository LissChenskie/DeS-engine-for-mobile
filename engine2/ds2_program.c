/* Engine 2: the vertex and fragment programs and their constants. See ds2_front.h.
 *
 * Vertex program, 32 bytes at 0x480: halfword 2 instructions, 4 the attributes it reads, 0xE first slot; words 8 its code, 0xC its own
 * constants (runs of { packet header, number, four floats }), 0x10 their bytes. The game's 256 constants are at 0x4D0.
 *
 * Fragment program, 48 bytes at 0x4A0: word 0 its place in GPU memory, 4 the interpolators it reads, 8 to 0xD three masks of texture
 * coordinates, 0x10 control, byte 0x14 registers, word 0x18 how many constants, 0x1C their list: first the values the old program
 * wrote last, then { number, place in the code } each. The game's 256 constants are at 0x14D0. The GPU of the PS3 kept constants
 * inside the code, so every new value was a patch of the program in memory. Here they are handed on as values. */
#include "ds2_front.h"

void ds2_flush_vertex_program(ds2_front* f)
{
    const uint8_t* const p = f->dev + 0x480;
    const int changed = memcmp(p, f->vertex_program, 16) != 0;
    if (changed || f->constants_dirty || !f->constants_given) for (uint32_t i = 0; i < 256u; i++) {
        const uint8_t* const v = f->dev + 0x4D0 + 16 * i;
        if (!memcmp(v, f->given_constant[i], 16) && f->constants_given) continue;
        memcpy(f->given_constant[i], v, 16);
        f->constant_changed[i] = 1;
        for (uint32_t k = 0; k < 4; k++) f->vertex_constant[i][k] = ds2_be32(v + 4 * k);
    }
    f->constants_given = 1;
    ds2_put(f, 0x1FF8, ds2_dev(f, 0x3130));
    if (!changed) return;
    memcpy(f->vertex_program, p, 16);
    f->vertex_code_new = 1;
    f->vertex_code = ds2_be32(p + 8);
    f->vertex_instructions = ds2_be32(p) & 0xFFFFu;
    ds2_put(f, 0x1FF0, ds2_be32(p + 2) & 0xFFFFu);
    const uint32_t n = ds2_be32(p + 0x10);
    const uint8_t* own = n && n <= 4096u ? f->mem(f->user, ds2_be32(p + 0xC), n) : NULL;
    if (!own) return;
    for (uint32_t at = 0; at + 8u <= n;) {
        const uint32_t words = ds2_be32(own + at) >> 18 & 0x7FFu, first = ds2_be32(own + at + 4);
        for (uint32_t k = 1; k < words && at + 8u + 4u * k <= n; k++) {
            const uint32_t to = 4u * first + k - 1u;
            if (to >= 4u * DS2_VERTEX_CONSTANTS) break;
            f->vertex_constant[to / 4u][to & 3u] = ds2_be32(own + at + 4u + 4u * k);
            f->constant_changed[to / 4u] = 1;
        }
        at += 4u + 4u * words;
    }
}

void ds2_flush_fragment_program(ds2_front* f, ds2_draw* d)
{
    const uint8_t* const p = f->dev + 0x4A0;
    const uint32_t place = ds2_be32(p);
    d->fragment_constants = 0;
    if (!place) return;
    f->fragment_code = place;
    ds2_put(f, 0x8E4, (place & 0x1FFFFFFFu) | 1u);
    ds2_put(f, 0x1FF4, (ds2_be32(p + 4) & ~0xFC0u) | (ds2_dev(f, 0x28F4) << 6 & 0xFC0u));
    const uint32_t uses = (uint32_t)p[8] << 8 | p[9], low = (uint32_t)p[10] << 8 | p[11], high = (uint32_t)p[12] << 8 | p[13];
    for (uint32_t i = 0; i < 16; i++)
        if (uses >> i & 1u) ds2_put(f, 0xB40 + 4 * i, (low >> i & 1u) | (high >> i & 1u) << 4);
    ds2_put(f, 0x1D60, (p[0x14] > 1 ? (uint32_t)p[0x14] << 24 : 0x2000000u) | ds2_be32(p + 0x10));

    const uint32_t n = ds2_be32(p + 0x18);
    if (!n || n > DS2_FRAGMENT_CONSTANTS) return;
    const uint8_t* const list = f->mem(f->user, ds2_be32(p + 0x1C) + 16u * n, 8u * n);
    if (!list) return;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t number = ds2_be32(list + 8 * i) & 255u;
        d->fragment_constant[i].at = ds2_be32(list + 8 * i + 4);
        for (uint32_t k = 0; k < 4; k++) d->fragment_constant[i].value[k] = ds2_dev(f, 0x14D0u + 16u * number + 4u * k);
    }
    d->fragment_constants = n;
}
