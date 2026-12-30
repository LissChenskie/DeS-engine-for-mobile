/* Engine 2: the draws. See ds2_front.h.
 *
 * The four commands are Direct3D 9's DrawPrimitive, DrawPrimitiveUP, DrawIndexedPrimitive and DrawIndexedPrimitiveUP. The UP ones carry
 * their vertices (then indices) in the queue behind them. The old program wrote draws out in runs of 256 elements and copied carried
 * data into the GPU's command buffer; here a draw stays one piece and points at the data where the game put it. */
#include "ds2_front.h"

/* The vertex layout: 16 entries of 8 bytes at 0x27D0: type, components, stream, 0, offset. The program says which it reads. */
static void attributes(ds2_front* f, ds2_draw* d, uint32_t carried, uint32_t stride)
{
    const uint32_t reads = ds2_dev(f, 0x484) >> 16;
    d->attributes = 0;
    for (uint32_t i = 0; i < 16; i++) {
        const uint8_t* const e = f->dev + 0x27D0 + 8 * i;
        ds2_attribute* const a = &d->attribute[i];
        if (!(reads >> i & 1u) || !e[0]) continue;
        const uint8_t* const s = f->dev + 0x370 + 16 * (e[2] & 15u);
        d->attributes |= 1u << i;
        a->type = e[0];
        a->components = e[1];
        if (carried) {
            a->stride = (uint8_t)stride;
            a->main_memory = 1;
            a->address = carried + ds2_be32(e + 4);
        } else {
            a->stride = s[9];
            a->main_memory = s[11] & 1u;
            a->address = ds2_be32(s) + ds2_be32(s + 4) + ds2_be32(e + 4);
        }
    }
}

uint32_t ds2_prepare(ds2_front* f, ds2_draw* d, const uint8_t e[16])
{
    const uint32_t cmd = e[3], a = ds2_be32(e + 4), b = ds2_be32(e + 8), c = ds2_be32(e + 12);
    memset(d, 0, offsetof(ds2_draw, fragment_constant));
    switch (cmd) {
    case 31:                                     /* primitive, first vertex, vertices */
        d->primitive = a; d->first = b; d->count = c;
        break;
    case 32:                                     /* primitive, vertices, bytes a vertex; the vertices follow */
        d->primitive = a; d->count = b; d->carried = 1;
        break;
    case 33:                                     /* primitive, first index, indices */
        d->primitive = a; d->first = b; d->count = c;
        d->indexed = 1;
        d->index_address = ds2_dev(f, 0x470);
        d->index_short = ds2_dev(f, 0x474) & 1u;
        d->index_main_memory = ds2_dev(f, 0x478) & 1u;
        break;
    case 34:                                     /* primitive, index type and bytes a vertex in one word; indices; vertices */
        d->primitive = e[4]; d->count = b; d->carried = 1;
        d->indexed = 1;
        d->index_short = e[5] & 1u;
        d->index_address = f->carried + c * (a & 0xFFFFu);        /* behind the vertices */
        d->index_main_memory = 1;
        break;
    default: return 0;
    }
    ds2_flush_state(f);
    ds2_flush_vertex_program(f);
    ds2_flush_fragment_program(f, d);
    if (d->carried && f->carried) d->carried = f->carried;
    attributes(f, d, d->carried, cmd == 32 ? c : a & 0xFFFFu);
    if (d->carried && !f->carried) return 1;
    for (uint32_t i = 0; i < 16; i++) {
        const ds2_attribute* const t = &d->attribute[i];
        const int on = d->attributes >> i & 1;
        ds2_put(f, 0x1740 + 4 * i, on ? t->type | (uint32_t)t->components << 4 | (uint32_t)t->stride << 8 : 2u);
        if (on) ds2_put(f, 0x1680 + 4 * i, t->address | (uint32_t)t->main_memory << 31);
    }
    ds2_put(f, 0x1714, 0);
    if (d->indexed) {
        ds2_put(f, 0x181C, (d->index_address + (d->first << (d->index_short ? 1 : 2))) & 0x1FFFFFFFu);
        ds2_put(f, 0x1820, d->index_main_memory | (uint32_t)d->index_short << 4);
        d->first = 0;
    }
    return 1;
}

uint32_t ds2_draw_command(ds2_front* f, const uint8_t e[16], uint32_t at)
{
    ds2_draw d;
    (void)at;
    if (!ds2_prepare(f, &d, e)) return 0;
    f->draw(f->user, &d);
    return 16u + (d.carried ? ds2_be32(e) >> 8 : 0u);
}
