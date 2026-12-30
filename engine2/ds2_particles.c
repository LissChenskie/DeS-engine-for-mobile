/* See ds2_particles.h. Guest memory is big-endian.
 *
 * A cluster's description (320 bytes; the rest of it is not used here):
 *   0x28 word, not 0: packed axes and normal go into the vertices   0x34 byte, not 0: the upright axis is (0,1,0)
 *   0x40 world matrix, three rows   0x70 time now   0x74, 0x78 width and height   0x7C colour, four bytes
 *   0xB0 positions, 16 bytes each   0xB4 time of birth, a float each   0xB8, 0xBC first and last, a ring of 0xC0 places
 *   0xD0 byte, not 0: draw the far ones first   0xD4 vertex buffer   0xD8 float: < 0 four vertices without light, else five
 *   lit ones, the share of light that does not depend on direction   0xDC byte, 0: the axes are the cluster's, not the camera's
 *   0xE4 kinds of the curves, two bits each   0xE8 light
 *   0xEC frame curve, 0xF0, 0xF4 size of a frame in the texture, 0xF8 frames in a row, 0x100 frames, 0x104 first frame, each
 *   0x108 colour curve   0x10C, 0x110 width curve and a factor each   0x118, 0x11C the same for the height
 *   0x124 turning speed curve, 0x130 time of the last call, 0x138 angle of each (kept), 0x13C byte each: turns the other way
 * A curve: { kind (0xE4 counts instead), times, values, number of keys }.
 * A vertex, 44 bytes: position, normal, up, right (packed 11:11:10), colour, u, v, light share, half size.
 *
 * Drawn four particles at a time: every quantity is a vector of four, and the vertices are written as rows of four words.
 * A curve is read out of guest memory once a task (clusters of one effect share theirs), its keys are found by halving, and
 * curves with the same times share the place found. */
#include "ds2_particles.h"
#include "ds2_simd.h"
#include <stdio.h>

#define PI  0x1.921fb4p+1f
#define TAU 0x1.921fb4p+2f

static inline float sum(f4 a) { return a.x + a.y + a.z + a.w; }
static inline f4 xyz(f4 a) { a.w = 0.0f; return a; }

/* ---- curves ---- */
#define KEYS   128
#define CURVES 32u
typedef struct {
    uint32_t at; unsigned kind; int wide; uint32_t task;         /* what this is; task 0: nothing */
    int32_t n; int sorted;
    int32_t length;                                              /* of a repeating one, in thousandths */
    uint32_t times;                                              /* address: the same for curves that share their keys */
    float t[KEYS];
    f4 v[KEYS];                                                  /* a colour, or the number in x (an integer: its bits) */
} curve;
typedef struct { uint32_t k[4]; f4 part; int between; } spot;   /* the keys in force and how far to the next */
static _Atomic uint32_t s_task_number;
static _Thread_local curve t_curves[CURVES + 5u];                /* the last five: for a cluster whose curves fall on one place */

static const curve* curve_open(const uint8_t* mem, uint32_t task, uint32_t at, unsigned kind, int wide, unsigned which)
{
    kind &= 3u;
    curve* c = &t_curves[(at >> 4 ^ at >> 9 ^ kind) % CURVES];
    if (c->task == task && c->at == at && c->kind == kind && c->wide == wide) return c;
    if (c->task == task) c = &t_curves[CURVES + which];          /* taken by another of this task, perhaps of this cluster */
    c->task = task; c->at = at; c->kind = kind; c->wide = wide; c->n = 0; c->times = 0; c->length = 0; c->sorted = 1;
    if (!at) return c;
    const uint8_t* const h = mem + at;
    const int32_t n = (int32_t)be32(h + 12);
    if (n < 1) return c;
    if (n > KEYS) return 0;
    c->times = be32(h + 4); c->n = n;
    const uint8_t *const times = mem + c->times, *const values = mem + be32(h + 8);
    for (int32_t i = 0; i < n; i++) {
        c->t[i] = bef(times + 4 * i);
        c->v[i] = wide ? bef4(values + 16 * i) : f4_all(bef(values + 4 * i));
        if (i && !(c->t[i] >= c->t[i - 1])) c->sorted = 0;
    }
    if (n > 1) { const float l = c->t[n - 1]; c->length = to_i(l < 0.0f ? l * 1000.0f - 0.5f : l * 1000.0f + 0.5f); }
    return c;
}
/* The last key not after t. */
static inline uint32_t key_before(const curve* c, float t)
{
    uint32_t k = 0, n = (uint32_t)c->n;
    if (!c->sorted) { for (k = n - 1u; k && c->t[k] > t; k--) { } return k; }
    while (n > 1u) { const uint32_t half = n >> 1; k += c->t[k + half] > t ? 0u : half; n -= half; }
    return k;
}
static inline void curve_find(const curve* c, f4 age, spot* s)
{
    if ((c->kind & 2u) && c->n > 1) {
        const int32_t b = c->length;
        for (unsigned i = 0; i < 4u; i++) {
            const float t = age[i];
            age[i] = b && b != -1 ? (float)(to_i(t < 0.0f ? t * 1000.0f - 0.5f : t * 1000.0f + 0.5f) % b) / 1000.0f : 0.0f;
        }
    }
    s->k[0] = key_before(c, age.x);
    if (age.x == age.y && age.x == age.z && age.x == age.w) s->k[1] = s->k[2] = s->k[3] = s->k[0];   /* born together */
    else { s->k[1] = key_before(c, age.y); s->k[2] = key_before(c, age.z); s->k[3] = key_before(c, age.w); }
    s->between = 0;
    s->part = f4_all(0.0f);
    if (!(c->kind & 1u) || c->n < 2) return;
    f4 a, b;
    for (unsigned i = 0; i < 4u; i++) { const uint32_t k = s->k[i]; a[i] = c->t[k]; b[i] = k + 1u < (uint32_t)c->n ? c->t[k + 1u] : a[i]; }
    const i4 apart = b != a;
    s->part = f4_pick(apart, (age - a) / f4_pick(apart, b - a, f4_all(1.0f)), f4_all(0.0f));
    s->between = i4_any(s->part != f4_all(0.0f));
}
static inline uint32_t next_key(const curve* c, uint32_t k) { return k + 1u < (uint32_t)c->n ? k + 1u : k; }
static inline f4 curve_f(const curve* c, const spot* s)
{
    if (c->n < 1) return f4_all(0.0f);
    const f4 a = { c->v[s->k[0]].x, c->v[s->k[1]].x, c->v[s->k[2]].x, c->v[s->k[3]].x };
    if (!s->between) return a;
    const f4 b = { c->v[next_key(c, s->k[0])].x, c->v[next_key(c, s->k[1])].x, c->v[next_key(c, s->k[2])].x, c->v[next_key(c, s->k[3])].x };
    return f4_pick(s->part != f4_all(0.0f), (f4_all(1.0f) - s->part) * a + s->part * b, a);
}
static inline void curve_v(const curve* c, const spot* s, f4 out[4])      /* out: red of four, green of four .. */
{
    for (unsigned i = 0; i < 4u; i++) {
        if (c->n < 1) { out[i] = f4_all(0.0f); continue; }
        const f4 a = c->v[s->k[i]];
        out[i] = s->part[i] != 0.0f ? a + (c->v[next_key(c, s->k[i])] - a) * s->part[i] : a;
    }
    f4_turn(&out[0], &out[1], &out[2], &out[3]);
}
static inline uint32_t curve_i(const curve* c, const spot* s, unsigned i)
{
    if (c->n < 1) return 0;
    const float p = s->part[i];
    const int32_t a = (int32_t)as_u4(c->v[s->k[i]]).x;
    return p != 0.0f ? (uint32_t)to_i((1.0f - p) * (float)a + p * (float)(int32_t)as_u4(c->v[next_key(c, s->k[i])]).x) : (uint32_t)a;
}

/* ---- a cluster ---- */
static inline uint32_t pack(f4 a)
{
    return (uint32_t)to_i(a.x * 1023.0f) + ((uint32_t)to_i(a.y * 1023.0f) << 11) + ((uint32_t)to_i(a.z * 511.0f) << 22);
}
static inline f4 unit(f4 a)
{
    const float l = sum(a * a);
    return l > 0.0f && l < INFINITY ? a * (1.0f / sqrtf(l)) : a;
}
static inline void sincos_of(f4 a, f4* s, f4* c)     /* |a| <= pi */
{
    const f4 q = a * a;
    *s = a * (1.0f + q * (-0.166666657f + q * (0.00833333284f + q * (-0.000198412687f + q * (2.75573188e-06f - q * 2.50521079e-08f)))));
    *c = 1.0f + q * (-0.5f + q * (0.0416666642f + q * (-0.00138888881f + q * (2.48015858e-05f + q * (-2.75573171e-07f + q * 2.08767559e-09f)))));
}
static inline void sincos_flat(f4 a, f4* s, f4* c)   /* the flat ones are turned by a rougher curve, kept as it is */
{
    const f4 q = a * a;
    *s = a * (1.0f + q * (-0.166521847f + q * (0.0081999125f - q * 0.000161475924f)));
    *c = 1.0f + q * (-0.495348006f + q * (0.0387825966f - q * 0.000924587948f));
}
typedef struct {
    uint8_t* angle;
    const uint8_t *pos, *birth, *fx, *fy, *start, *back;
    const curve *frame, *colour, *width, *height, *turn;
    f4 world[4], place[4], X, Y, Z, N, base, light[4], flat[2];
    float now, dt, w, h, fu, fv, share;
    uint32_t across, frames, packed[3];
    int lit;
    /* the lit ones: what does not depend on the particle */
    f4 xx, xy, yx, yy;
} cluster;

typedef struct { f4 sx, sy, a, u0, v0, u1, v1, colour[4]; f4x3 at; } four;

static inline float wrapped(float a)
{
    if (!(a > -1e6f && a < 1e6f)) a = 0.0f;                          /* the loops below would not end */
    while (a < -PI) a += TAU;
    while (a > PI) a -= TAU;
    return a == PI ? a - TAU : a;
}
static inline void four_of(const cluster* c, const uint32_t i[4], unsigned many, four* o)
{
    const f4 zero = f4_all(0.0f), born = bef_at(c->birth, i);
    const f4 age = f4_pick(f4_all(c->now) > born, c->now - born, zero);
    /* curves over the same keys share the place found */
    const curve* const of[5] = { c->frame, c->colour, c->width, c->height, c->turn };
    spot found[5]; const spot* at[5];
    for (unsigned k = 0; k < 5u; k++) {
        at[k] = &found[k];
        if (of[k]->n < 1 || (k == 4u && c->dt == 0.0f)) continue;
        unsigned j = 0;
        while (j < k && !(of[j]->n == of[k]->n && of[j]->times == of[k]->times && of[j]->kind == of[k]->kind)) j++;
        if (j < k) at[k] = at[j]; else curve_find(of[k], age, &found[k]);
    }
    f4 row, column;
    for (unsigned k = 0; k < 4u; k++) {
        uint32_t f = curve_i(c->frame, at[0], k) + (c->start ? be32(c->start + 4u * i[k]) : 0u);
        if (c->frames) f %= c->frames;
        const uint32_t r = c->across ? f / c->across : 0u;
        row[k] = (float)r; column[k] = (float)(f - r * c->across);
        if (!c->across) column[k] = 0.0f;
    }
    o->u0 = c->fu * column; o->v0 = c->fv * row;
    o->u1 = c->fu + o->u0; o->v1 = c->fv + o->v0;
    curve_v(c->colour, at[1], o->colour);
    for (unsigned k = 0; k < 4u; k++) o->colour[k] *= c->base[k];
    o->sx = c->w * (bef_at(c->fx, i) * curve_f(c->width, at[2]));
    o->sy = c->h * (bef_at(c->fy, i) * curve_f(c->height, at[3]));
    f4 a = bef_at(c->angle, i);
    if (c->dt != 0.0f) {
        f4 d;
        for (unsigned k = 0; k < 4u; k++) d[k] = c->back[i[k]] ? -c->dt : c->dt;
        a += d * curve_f(c->turn, at[4]);
    }
    if (i4_any(~((a > f4_all(-PI)) & (a < f4_all(PI))))) for (unsigned k = 0; k < 4u; k++) a[k] = wrapped(a[k]);
    o->a = a;
    const u4 kept = u4_swap(as_u4(a));
    for (unsigned k = 0; k < many; k++) { const uint32_t v = kept[k]; memcpy(c->angle + 4u * i[k], &v, 4); }
    f4 x = bef4(c->pos + 16u * i[0]), y = bef4(c->pos + 16u * i[1]), z = bef4(c->pos + 16u * i[2]), w = bef4(c->pos + 16u * i[3]);
    f4_turn(&x, &y, &z, &w);
    const f4* const m = c->place;
    o->at.x = m[0].x * x + m[1].x * y + m[2].x * z + m[3].x * w;
    o->at.y = m[0].y * x + m[1].y * y + m[2].y * z + m[3].y * w;
    o->at.z = m[0].z * x + m[1].z * y + m[2].z * z + m[3].z * w;
}
/* One corner of four particles: eleven words each, `step` bytes from one particle to the next. The last row starts a word
 * early, so nothing is written past the vertex. */
static inline void corner(const cluster* c, uint8_t* o, size_t step, unsigned many, f4x3 at, u4 colour, f4 u, f4 v, f4 size)
{
    f4 a = at.x, b = at.y, d = at.z, e = as_f4(u4_all(c->packed[0]));
    f4 f = as_f4(u4_all(c->packed[1])), g = as_f4(u4_all(c->packed[2])), h = as_f4(colour), i = u;
    f4 j = u, k = v, l = f4_all(c->share), m = size;
    f4_turn(&a, &b, &d, &e); f4_turn(&f, &g, &h, &i); f4_turn(&j, &k, &l, &m);
    const f4 one[4] = { a, b, d, e }, two[4] = { f, g, h, i }, three[4] = { j, k, l, m };
    for (unsigned n = 0; n < many; n++, o += step) {
        const u4 p = u4_swap(as_u4(one[n])), q = u4_swap(as_u4(two[n])), r = u4_swap(as_u4(three[n]));
        memcpy(o, &p, 16); memcpy(o + 16, &q, 16); memcpy(o + 28, &r, 16);
    }
}
static void draw_flat(const cluster* c, const uint32_t i[4], unsigned many, uint8_t* o)
{
    four q; f4 s, k;
    four_of(c, i, many, &q);
    sincos_flat(q.a, &s, &k);
    s *= 0.5f; k *= 0.5f;
    const f4 ax = q.sx * (-k - s), ay = q.sy * (k - s), bx = q.sx * (k - s), by = q.sy * (k + s);
    const f4 X = c->flat[0], Y = c->flat[1];
    const f4x3 a = { X.x * ax + Y.x * ay, X.y * ax + Y.y * ay, X.z * ax + Y.z * ay };
    const f4x3 b = { X.x * bx + Y.x * by, X.y * bx + Y.y * by, X.z * bx + Y.z * by };
    const f4 size = (q.sx + q.sy) * 0.5f;
    const u4 colour = (f4_to_u(q.colour[0] * 255.0f) & 255u) << 24 | (f4_to_u(q.colour[1] * 255.0f) & 255u) << 16 |
                      (f4_to_u(q.colour[2] * 255.0f) & 255u) << 8 | (f4_to_u(q.colour[3] * 255.0f) & 255u);
    corner(c, o,       176, many, f4x3_add(q.at, a), colour, q.u0, q.v0, size);
    corner(c, o + 44,  176, many, f4x3_add(q.at, b), colour, q.u1, q.v0, size);
    corner(c, o + 88,  176, many, f4x3_sub(q.at, b), colour, q.u0, q.v1, size);
    corner(c, o + 132, 176, many, f4x3_sub(q.at, a), colour, q.u1, q.v1, size);
}
/* Light on four corners. The three rows of light that a normal's y scales and the constant one are the cluster's. */
static inline u4 shade(const cluster* c, f4 r, f4 g, f4 b, u4 alpha, f4 facing, f4 ny)
{
    const f4 *const l = c->light, s = f4_sat(facing * (1.0f - c->share) + c->share), up = ny + 1.0f;
    return f4_to_u(f4_sat(r * (l[0].x * s + l[2].x * up + l[3].x)) * 255.0f + 0.5f) << 24 |
           f4_to_u(f4_sat(g * (l[0].y * s + l[2].y * up + l[3].y)) * 255.0f + 0.5f) << 16 |
           f4_to_u(f4_sat(b * (l[0].z * s + l[2].z * up + l[3].z)) * 255.0f + 0.5f) << 8 | alpha;
}
static inline u4 lit(const cluster* c, const four* q, u4 alpha, f4x3 n)
{
    const f4 d = c->light[1];
    return shade(c, q->colour[0], q->colour[1], q->colour[2], alpha, n.x * d.x + n.y * d.y + n.z * d.z, n.y);
}
static void draw_lit(const cluster* c, const uint32_t i[4], unsigned many, uint8_t* o)
{
    four q; f4 s, k;
    four_of(c, i, many, &q);
    sincos_of(q.a, &s, &k);
    const f4 cx = c->flat[0], cy = c->flat[1];                       /* the camera's axes */
    /* the cluster's axes turned about its normal, seen along the camera's: v*k + (z x v)*s + z*(z.v)*(1-k), dotted */
    const f4 r = 1.0f - k;
    const f4 xx = (c->xx.x * k + c->xx.y * s + c->xx.z * r) * q.sx * 0.5f, xy = (c->xy.x * k + c->xy.y * s + c->xy.z * r) * q.sy * 0.5f;
    const f4 yx = (c->yx.x * k + c->yx.y * s + c->yx.z * r) * q.sx * 0.5f, yy = (c->yy.x * k + c->yy.y * s + c->yy.z * r) * q.sy * 0.5f;
    const f4x3 a = { cx.x * xx + cy.x * xy, cx.y * xx + cy.y * xy, cx.z * xx + cy.z * xy };
    const f4x3 b = { cx.x * yx + cy.x * yy, cx.y * yx + cy.y * yy, cx.z * yx + cy.z * yy };
    const f4 size = (q.sx + q.sy) * 0.5f;
    const f4 lean = f4_all(0x1.ccd20ap-1f);                          /* the corners' normals lean outwards */
    const f4x3 up = { f4_all(c->N.x * 0x1.996fa8p-4f), f4_all(c->N.y * 0x1.996fa8p-4f), f4_all(c->N.z * 0x1.996fa8p-4f) };
    const f4x3 ba = f4x3_sub(b, a), ab = f4x3_add(a, b), e = f4x3_by(f4x3_unit(ba), lean), f = f4x3_by(f4x3_unit(ab), lean);
    const u4 alpha = f4_to_u(f4_sat(q.colour[3]) * 255.0f + 0.5f);
    /* centre: the middle vertex's normal counts with a fourth component of 1, so the light's own fourth is added */
    const u4 middle = shade(c, q.colour[0], q.colour[1], q.colour[2], alpha, f4_all(sum(c->N * c->light[1]) + c->light[1].w), f4_all(c->N.y));
    corner(c, o,       220, many, q.at,               middle, (q.u0 + q.u1) * 0.5f, (q.v0 + q.v1) * 0.5f, size);
    corner(c, o + 44,  220, many, f4x3_add(q.at, ba), lit(c, &q, alpha, f4x3_unit(f4x3_add(up, e))), q.u0, q.v0, size);
    corner(c, o + 88,  220, many, f4x3_add(q.at, ab), lit(c, &q, alpha, f4x3_unit(f4x3_add(up, f))), q.u1, q.v0, size);
    corner(c, o + 132, 220, many, f4x3_sub(q.at, ba), lit(c, &q, alpha, f4x3_unit(f4x3_sub(up, e))), q.u1, q.v1, size);
    corner(c, o + 176, 220, many, f4x3_sub(q.at, ab), lit(c, &q, alpha, f4x3_unit(f4x3_sub(up, f))), q.u0, q.v1, size);
}
/* What the axis v contributes along the camera's axis u when it is turned about z: with cosine, sine, 1 - cosine. */
static inline f4 turned(f4 v, f4 z, f4 u)
{
    const f4 across = z.yzxw * v.zxyw - z.zxyw * v.yzxw;
    return (f4){ sum(xyz(v) * u), sum(xyz(across) * u), sum(z * v) * sum(xyz(z) * u), 0.0f };
}

typedef struct { float key; uint16_t i; } place;
/* Far first. A binary-merge sort: at most 300, and equal keys keep their order, so they do not flicker. */
static void sort_far(place* a, unsigned n)
{
    place t[DS2_CLUSTER_PARTICLES];
    for (unsigned i = 0; i < n; i += 8u) for (unsigned j = i + 1u; j < i + 8u && j < n; j++) {
        const place x = a[j]; unsigned k = j;
        while (k > i && a[k - 1u].key < x.key) { a[k] = a[k - 1u]; k--; }
        a[k] = x;
    }
    place *s = a, *d = t;
    for (unsigned w = 8u; w < n; w *= 2u) {
        for (unsigned i = 0; i < n; i += 2u * w) {
            const unsigned m = i + w < n ? i + w : n, e = i + 2u * w < n ? i + 2u * w : n;
            unsigned x = i, y = m;
            for (unsigned k = i; k < e; k++) d[k] = y >= e || (x < m && s[x].key >= s[y].key) ? s[x++] : s[y++];
        }
        place* const h = s; s = d; d = h;
    }
    if (s != a) memcpy(a, s, n * sizeof *a);
}

void ds2_particles_open(ds2_particles* p, uint8_t* mem, uint32_t argument, int placed)
{
    const uint8_t* const a = mem + argument;
    do p->task = ++s_task_number; while (!p->task);
    p->mem = mem; p->placed = placed; p->clusters = be32(a); p->list = be32(a + 4); p->lights = be32(a + 0x60);
    for (unsigned i = 0; i < 16u; i++) p->camera[i >> 2][i & 3u] = bef(a + 0x20 + 4u * i);
}

uint32_t ds2_particles_weight(const ds2_particles* p, uint32_t n)
{
    const uint8_t* const record = p->mem + p->list + 32u * n;
    const uint32_t at = be32(record);
    if (!at || !be32(record + 4)) return 0;
    const uint32_t first = be32(p->mem + at + 0xB8), last = be32(p->mem + at + 0xBC), places = be32(p->mem + at + 0xC0);
    if (first >= places || last >= places || places > DS2_CLUSTER_PARTICLES) return 0;
    const uint32_t many = first > last ? places - first + last + 1u : last - first + 1u;
    return bef(p->mem + at + 0xD8) < 0.0f ? many : many * 2u;    /* the lit ones: a vertex more, and the light */
}

/* All of a cluster but its particles. 0: nothing to draw. */
typedef struct { uint32_t places, out; int32_t first, last; int sorted; f4 eye; uint8_t* d; } ring;
static int cluster_open(const ds2_particles* p, uint32_t n, cluster* to, ring* g)
{
    uint8_t* const mem = p->mem;
    const uint8_t* const record = mem + p->list + 32u * n;
    const uint32_t at = be32(record);
    if (!at || !be32(record + 4)) return 0;
    cluster c;
    memset(&c, 0, sizeof c);
    uint8_t* const d = mem + at;
    const uint32_t places = be32(d + 0xC0), out = be32(d + 0xD4);
    const int32_t first = (int32_t)be32(d + 0xB8), last = (int32_t)be32(d + 0xBC);
    if (!places || places > DS2_CLUSTER_PARTICLES || !out || first < 0 || last < 0 ||
        (uint32_t)first >= places || (uint32_t)last >= places) return 0;
    const uint32_t kinds = be32(d + 0xE4);
    c.pos = mem + be32(d + 0xB0); c.birth = mem + be32(d + 0xB4);
    c.frame = curve_open(mem, p->task, be32(d + 0xEC), kinds >> 6, 0, 0); c.colour = curve_open(mem, p->task, be32(d + 0x108), kinds, 1, 1);
    c.width = curve_open(mem, p->task, be32(d + 0x10C), kinds >> 2, 0, 2); c.height = curve_open(mem, p->task, be32(d + 0x118), kinds >> 4, 0, 3);
    c.turn = curve_open(mem, p->task, be32(d + 0x124), kinds >> 8, 0, 4);
    if (!c.frame || !c.colour || !c.width || !c.height || !c.turn) {
        static int told;
        if (!told) { told = 1; fprintf(stderr, "[engine2] particles: a curve of more than %d keys, its cluster is not drawn\n", KEYS); }
        return 0;
    }
    c.fx = mem + be32(d + 0x110); c.fy = mem + be32(d + 0x11C);
    c.start = be32(d + 0x104) ? mem + be32(d + 0x104) : 0;
    c.angle = mem + be32(d + 0x138); c.back = mem + be32(d + 0x13C);
    c.fu = bef(d + 0xF0); c.fv = bef(d + 0xF4); c.across = be32(d + 0xF8); c.frames = be32(d + 0x100);
    c.now = bef(d + 0x70); c.w = bef(d + 0x74); c.h = bef(d + 0x78);
    c.dt = c.now - bef(d + 0x130);
    for (unsigned i = 0; i < 4u; i++) c.base[i] = (float)d[0x7C + i] / 255.0f;
    for (unsigned i = 0; i < 4u; i++) c.world[i] = (f4){ bef(d + 0x40 + 4u * i), bef(d + 0x50 + 4u * i), bef(d + 0x60 + 4u * i), i == 3u ? 1.0f : 0.0f };
    memcpy(c.place, c.world, sizeof c.place);
    if (p->placed) for (unsigned i = 0; i < 4u; i++) { c.place[i] = (f4){ 0, 0, 0, i == 3u }; if (i < 3u) c.place[i][i] = 1.0f; }
    f4 cam[4];
    memcpy(cam, p->camera, sizeof cam);
    const float share = bef(d + 0xD8);
    c.lit = !(share < 0.0f);
    c.share = c.lit ? share : 0.0f;
    const int upright = d[0x34] != 0, faces = d[0xDC] != 0;
    c.X = faces ? cam[0] : c.world[0];
    c.Y = faces ? upright ? (f4){ 0, 1, 0, 0 } : cam[1] : c.world[1];
    f4 z = faces ? upright ? cam[2] * (f4){ 1, 0, 1, 0 } : cam[2] : c.world[2];
    if (!(fabsf(z.x) > 0x1p-23f || fabsf(z.y) > 0x1p-23f || fabsf(z.z) > 0x1p-23f || fabsf(z.w) > 0x1p-23f)) z = (f4){ 0, 0, 1, 0 };
    c.Z = unit(xyz(z));
    c.N = xyz(c.Y.yzxw * c.X.zxyw - c.Y.zxyw * c.X.yzxw);
    c.flat[0] = c.lit ? cam[0] : c.X; c.flat[1] = c.lit ? cam[1] : c.Y;
    const int packs = c.lit || be32(d + 0x28);
    c.packed[0] = packs ? pack(c.N) : 0u; c.packed[1] = packs ? pack(c.Y) : 0u; c.packed[2] = packs ? pack(c.X) : 0u;
    if (c.lit) {
        const uint32_t l = be32(d + 0xE8);
        c.light[0] = (f4){ 1, 1, 1, 1 }; c.light[1] = (f4){ 0, 0, 1, 0 };        /* the program's own default */
        c.light[2] = (f4){ 0, 0, 0, 0 }; c.light[3] = (f4){ 0.5f, 0.5f, 0.5f, 1.0f };
        if (p->lights && l < 64u) for (unsigned i = 0; i < 4u; i++) c.light[i] = bef4(mem + p->lights + 64u * l + 16u * i);
    }
    *to = c;
    *g = (ring){ places, out, first, last, d[0xD0] != 0, cam[3], d };
    return 1;
}

unsigned ds2_particles_cluster(const ds2_particles* p, uint32_t n)
{
    cluster c; ring g;
    if (!cluster_open(p, n, &c, &g)) return 0;
    uint8_t *const mem = p->mem, *const d = g.d;
    const uint32_t places = g.places, out = g.out;
    const int32_t first = g.first, last = g.last;
    const f4 eye = g.eye;
    /* the order: as they lie in the ring, or far ones first */
    place order[DS2_CLUSTER_PARTICLES];
    unsigned count = 0;
    const int sorted = d[0xD0] != 0;
    for (uint32_t i = sorted && first > last ? 0u : (uint32_t)first, left = first > last ? places - (uint32_t)first + (uint32_t)last + 1u : (uint32_t)(last - first) + 1u; left; left--) {
        order[count].i = (uint16_t)i;
        if (sorted) {
            const f4 q = bef4(c.pos + 16u * i);
            const f4 r = xyz(c.place[0] * q.x + c.place[1] * q.y + c.place[2] * q.z + c.place[3] * q.w - eye);
            order[count].key = sum(r * r);
        }
        count++;
        if (sorted && first > last && i == (uint32_t)last) i = (uint32_t)first;
        else if (++i == places) i = 0;
    }
    if (sorted) sort_far(order, count);
    if (c.lit) {
        const f4 cx = xyz(c.flat[0]), cy = xyz(c.flat[1]), X = xyz(c.X), Y = xyz(c.Y);
        c.xx = turned(X, c.Z, cx); c.xy = turned(X, c.Z, cy); c.yx = turned(Y, c.Z, cx); c.yy = turned(Y, c.Z, cy);
    }
    uint8_t* o = mem + out;
    const size_t step = c.lit ? 220u : 176u;
    for (unsigned i = 0; i < count; i += 4u, o += 4u * step) {
        const unsigned many = count - i < 4u ? count - i : 4u;
        uint32_t four[4];                                        /* the last few: the last one repeated, not written */
        for (unsigned k = 0; k < 4u; k++) four[k] = order[k < many ? i + k : i + many - 1u].i;
        if (c.lit) draw_lit(&c, four, many, o); else draw_flat(&c, four, many, o);
    }
    memcpy(d + 0x130, d + 0x70, 4);
    return count;
}

/* ---- for the video chip ---- */
static inline void put4(uint32_t* o, f4 v) { memcpy(o, &v, 16); }
uint32_t ds2_particles_job(const ds2_particles* p, uint32_t n, uint32_t* to, uint32_t room, uint32_t base, ds2_particles_drawn* what)
{
    cluster c; ring g;
    if (!cluster_open(p, n, &c, &g)) return 0;
    const uint32_t places = g.places;
    const curve* const of[4] = { c.frame, c.colour, c.width, c.height };
    uint32_t need = DS2_JOB_HEAD + places * (4u + 1u + 1u + 1u + 1u + (c.start ? 1u : 0u));
    for (unsigned i = 0; i < 4u; i++) {
        if (!of[i]->sorted) return 0;                            /* the search by halves would go another way: the processor draws it */
        need += (uint32_t)(of[i]->n > 0 ? of[i]->n : 0) * (i == 1u ? 5u : 2u);
    }
    if (need > room) return 0;
    const uint32_t count = g.first > g.last ? places - (uint32_t)g.first + (uint32_t)g.last + 1u : (uint32_t)(g.last - g.first) + 1u;
    /* the angles: kept from call to call in the game's memory */
    if (c.dt != 0.0f)
        for (uint32_t i = 0; i < count; i += 4u) {
            uint32_t at[4];
            for (unsigned k = 0; k < 4u; k++) at[k] = ((uint32_t)g.first + (i + k < count ? i + k : count - 1u)) % places;
            const f4 born = bef_at(c.birth, at), age = f4_pick(f4_all(c.now) > born, c.now - born, f4_all(0.0f));
            f4 a = bef_at(c.angle, at), d;
            if (c.turn->n > 0) {
                spot s; curve_find(c.turn, age, &s);
                for (unsigned k = 0; k < 4u; k++) d[k] = c.back[at[k]] ? -c.dt : c.dt;
                a += d * curve_f(c.turn, &s);
            }
            for (unsigned k = 0; k < 4u && i + k < count; k++) { const uint32_t v = __builtin_bswap32(as_u4(f4_all(wrapped(a[k]))).x); memcpy(c.angle + 4u * at[k], &v, 4); }
        }
    memset(to, 0, DS2_JOB_HEAD * 4u);
    to[0] = (uint32_t)g.first; to[1] = (uint32_t)g.last; to[2] = places; to[3] = count;
    to[4] = (c.lit ? 1u : 0u) | (g.sorted ? 2u : 0u); to[5] = c.across; to[6] = c.frames;
    const float f[6] = { c.now, c.w, c.h, c.fu, c.fv, c.share };
    memcpy(to + 7, f, sizeof f); memcpy(to + 13, c.packed, 12);
    put4(to + 24, c.base);
    for (unsigned i = 0; i < 4u; i++) put4(to + 28 + 4u * i, c.place[i]);
    put4(to + 44, c.flat[0]); put4(to + 48, c.flat[1]); put4(to + 52, g.eye); put4(to + 56, c.N);
    if (c.lit) {
        const f4 cx = xyz(c.flat[0]), cy = xyz(c.flat[1]), X = xyz(c.X), Y = xyz(c.Y);
        for (unsigned i = 0; i < 4u; i++) put4(to + 60 + 4u * i, c.light[i]);
        put4(to + 76, turned(X, c.Z, cx)); put4(to + 80, turned(X, c.Z, cy)); put4(to + 84, turned(Y, c.Z, cx)); put4(to + 88, turned(Y, c.Z, cy));
    }
    uint32_t o = DS2_JOB_HEAD;
    const struct { const uint8_t* from; uint32_t words, slot; } array[6] = {
        { c.pos, 4, 16 }, { c.birth, 1, 17 }, { c.fx, 1, 18 }, { c.fy, 1, 19 }, { c.start, 1, 20 }, { c.angle, 1, 21 } };
    for (unsigned i = 0; i < 6u; i++) {
        if (!array[i].from) continue;
        memcpy(to + o, array[i].from, places * array[i].words * 4u);
        to[array[i].slot] = base + o; o += places * array[i].words;
    }
    for (unsigned i = 0; i < 4u; i++) {
        uint32_t* const h = to + 92u + 5u * i;
        const uint32_t keys = of[i]->n > 0 ? (uint32_t)of[i]->n : 0u;
        h[0] = keys; h[1] = of[i]->kind; h[2] = (uint32_t)of[i]->length; h[3] = base + o; h[4] = base + o + keys;
        memcpy(to + o, of[i]->t, keys * 4u); o += keys;
        if (i == 1u) { memcpy(to + o, of[i]->v, keys * 16u); o += keys * 4u; }
        else for (uint32_t k = 0; k < keys; k++) to[o++] = as_u4(of[i]->v[k]).x;
    }
    memcpy(g.d + 0x130, g.d + 0x70, 4);
    *what = (ds2_particles_drawn){ g.out, count, (uint32_t)c.lit };
    return o;
}
void ds2_particles_job_at(uint32_t* job, uint32_t base)
{
    for (unsigned i = 16u; i < 22u; i++) if (job[i] || i != 20u) job[i] += base;       /* 20: the first frames, 0 when there are none */
    for (unsigned i = 0; i < 4u; i++) { job[95u + 5u * i] += base; job[96u + 5u * i] += base; }
}
int ds2_particles_what(const ds2_particles* p, uint32_t n, ds2_particles_drawn* what)
{
    const uint8_t* const record = p->mem + p->list + 32u * n;
    const uint32_t at = be32(record);
    if (!at || !be32(record + 4)) return 0;
    const uint8_t* const d = p->mem + at;
    const uint32_t first = be32(d + 0xB8), last = be32(d + 0xBC), places = be32(d + 0xC0);
    if (first >= places || last >= places || places > DS2_CLUSTER_PARTICLES || !be32(d + 0xD4)) return 0;
    *what = (ds2_particles_drawn){ be32(d + 0xD4), first > last ? places - first + last + 1u : last - first + 1u, !(bef(d + 0xD8) < 0.0f) };
    return 1;
}
