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
 * A vertex, 44 bytes: position, normal, up, right (packed 11:11:10), colour, u, v, light share, half size. */
#include "ds2_particles.h"
#include <math.h>
#include <string.h>

typedef float v4 __attribute__((ext_vector_type(4)));
#define PI  0x1.921fb4p+1f
#define TAU 0x1.921fb4p+2f

static inline uint32_t rd(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline float rdf(const uint8_t* p) { const uint32_t v = rd(p); float f; memcpy(&f, &v, 4); return f; }
static inline void wr(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline void wrf(uint8_t* p, float f) { uint32_t v; memcpy(&v, &f, 4); wr(p, v); }
static inline v4 rdv(const uint8_t* p) { return (v4){ rdf(p), rdf(p + 4), rdf(p + 8), rdf(p + 12) }; }
static inline float sum(v4 a) { return a.x + a.y + a.z + a.w; }
static inline float sat(float x) { return x > 0.0f ? x < 1.0f ? x : 1.0f : 0.0f; }
static inline v4 xyz(v4 a) { a.w = 0.0f; return a; }
/* to an integer as the SPU does: towards 0, kept in range */
static inline int32_t toi(float x) { return x >= 2147483648.0f ? INT32_MAX : x <= -2147483648.0f ? INT32_MIN : x != x ? 0 : (int32_t)x; }
static inline uint32_t tou(float x) { return x >= 4294967296.0f ? UINT32_MAX : x > 0.0f ? (uint32_t)x : 0u; }

typedef struct { const uint8_t *times, *values; int32_t n; unsigned kind; float length; } curve;   /* kind: 1 between keys, 2 repeats */

static curve curve_open(const uint8_t* mem, uint32_t at, unsigned kind)
{
    curve c = { 0, 0, 0, kind & 3u, 0.0f };
    if (!at) return c;
    const uint8_t* const h = mem + at;
    c.times = mem + rd(h + 4); c.values = mem + rd(h + 8); c.n = (int32_t)rd(h + 12);
    if (c.n > 1) c.length = rdf(c.times + 4 * (c.n - 1));
    return c;
}
/* The key in force at time t and how far it is to the next one (0: take the key alone). */
static inline int32_t curve_key(const curve* c, float t, float* part)
{
    *part = 0.0f;
    if ((c->kind & 2u) && c->n > 1) {
        const int32_t a = toi(t < 0.0f ? t * 1000.0f - 0.5f : t * 1000.0f + 0.5f);
        const int32_t b = toi(c->length < 0.0f ? c->length * 1000.0f - 0.5f : c->length * 1000.0f + 0.5f);
        if (b && b != -1) t = (float)(a % b) / 1000.0f; else t = 0.0f;
    }
    int32_t k = c->n - 1;
    while (k > 0 && rdf(c->times + 4 * k) > t) k--;
    if (k < 0) k = 0;
    if ((c->kind & 1u) && k + 1 < c->n) {
        const float a = rdf(c->times + 4 * k), b = rdf(c->times + 4 * k + 4);
        if (b != a) *part = (t - a) / (b - a);
    }
    return k;
}
static inline float curve_f(const curve* c, float t)
{
    if (c->n < 1) return 0.0f;
    float p; const int32_t k = curve_key(c, t, &p);
    const float a = rdf(c->values + 4 * k);
    return p != 0.0f ? (1.0f - p) * a + p * rdf(c->values + 4 * k + 4) : a;
}
static inline v4 curve_v(const curve* c, float t)
{
    if (c->n < 1) return (v4){ 0, 0, 0, 0 };
    float p; const int32_t k = curve_key(c, t, &p);
    const v4 a = rdv(c->values + 16 * k);
    return p != 0.0f ? a + (rdv(c->values + 16 * k + 16) - a) * p : a;
}
static inline uint32_t curve_i(const curve* c, float t)
{
    if (c->n < 1) return 0;
    float p; const int32_t k = curve_key(c, t, &p);
    const uint32_t a = rd(c->values + 4 * k);
    return p != 0.0f ? (uint32_t)toi((1.0f - p) * (float)(int32_t)a + p * (float)(int32_t)rd(c->values + 4 * k + 4)) : a;
}

static inline uint32_t pack(v4 a)
{
    return (uint32_t)toi(a.x * 1023.0f) + ((uint32_t)toi(a.y * 1023.0f) << 11) + ((uint32_t)toi(a.z * 511.0f) << 22);
}
static inline v4 unit(v4 a)
{
    const float l = sum(a * a);
    return l > 0.0f && l < INFINITY ? a * (1.0f / sqrtf(l)) : a;
}
static inline void sincos_of(float a, float* s, float* c)     /* |a| <= pi */
{
    const float q = a * a;
    *s = a * (1.0f + q * (-0.166666657f + q * (0.00833333284f + q * (-0.000198412687f + q * (2.75573188e-06f - q * 2.50521079e-08f)))));
    *c = 1.0f + q * (-0.5f + q * (0.0416666642f + q * (-0.00138888881f + q * (2.48015858e-05f + q * (-2.75573171e-07f + q * 2.08767559e-09f)))));
}
static inline void sincos_flat(float a, float* s, float* c)   /* the flat ones are turned by a rougher curve, kept as it is */
{
    const float q = a * a;
    *s = a * (1.0f + q * (-0.166521847f + q * (0.0081999125f - q * 0.000161475924f)));
    *c = 1.0f + q * (-0.495348006f + q * (0.0387825966f - q * 0.000924587948f));
}

typedef struct {
    const ds2_particles* p;
    uint8_t *mem, *d, *angle;
    const uint8_t *pos, *birth, *fx, *fy, *start, *back;
    curve frame, colour, width, height, turn;
    v4 world[4], place[4], X, Y, Z, N, base, light[4], flat[2];
    float now, dt, w, h, fu, fv, share;
    uint32_t across, frames, packed[3];
    int lit;
} cluster;

typedef struct { float sx, sy, a, u0, v0, u1, v1; v4 colour, at; } particle;

static inline void particle_of(cluster* c, uint32_t i, particle* o)
{
    const float born = rdf(c->birth + 4u * i), age = c->now > born ? c->now - born : 0.0f;
    uint32_t f = curve_i(&c->frame, age) + (c->start ? rd(c->start + 4u * i) : 0u);
    if (c->frames) f %= c->frames;
    const uint32_t row = c->across ? f / c->across : 0u, column = c->across ? f % c->across : 0u;
    o->u0 = c->fu * (float)column; o->v0 = c->fv * (float)row;
    o->u1 = c->fu + o->u0; o->v1 = c->fv + o->v0;
    o->sx = c->w * (rdf(c->fx + 4u * i) * curve_f(&c->width, age));
    o->sy = c->h * (rdf(c->fy + 4u * i) * curve_f(&c->height, age));
    o->colour = curve_v(&c->colour, age) * c->base;
    float a = rdf(c->angle + 4u * i);
    if (c->dt != 0.0f) a += (c->back[i] ? -c->dt : c->dt) * curve_f(&c->turn, age);
    if (!(a > -1e6f && a < 1e6f)) a = 0.0f;                          /* the loops below would not end */
    while (a < -PI) a += TAU;
    while (a > PI) a -= TAU;
    if (a == PI) a -= TAU;
    wrf(c->angle + 4u * i, a);
    o->a = a;
    const v4 q = rdv(c->pos + 16u * i);
    o->at = c->place[0] * q.x + c->place[1] * q.y + c->place[2] * q.z + c->place[3] * q.w;
}
static inline void vertex(const cluster* c, uint8_t* o, v4 at, uint32_t colour, float u, float v, float size)
{
    wrf(o, at.x); wrf(o + 4, at.y); wrf(o + 8, at.z);
    wr(o + 12, c->packed[0]); wr(o + 16, c->packed[1]); wr(o + 20, c->packed[2]);
    wr(o + 24, colour);
    wrf(o + 28, u); wrf(o + 32, v); wrf(o + 36, c->share); wrf(o + 40, size);
}
static void draw_flat(cluster* c, uint32_t i, uint8_t* o)
{
    particle q;
    particle_of(c, i, &q);
    float s, k;
    sincos_flat(q.a, &s, &k);
    s *= 0.5f; k *= 0.5f;
    const v4 a = c->flat[0] * (q.sx * (-k - s)) + c->flat[1] * (q.sy * (k - s));
    const v4 b = c->flat[0] * (q.sx * (k - s)) + c->flat[1] * (q.sy * (k + s));
    const float size = (q.sx + q.sy) * 0.5f;
    const v4 g = q.colour * 255.0f;
    const uint32_t colour = (tou(g.x) & 255u) << 24 | (tou(g.y) & 255u) << 16 | (tou(g.z) & 255u) << 8 | (tou(g.w) & 255u);
    vertex(c, o,       q.at + a, colour, q.u0, q.v0, size);
    vertex(c, o + 44,  q.at + b, colour, q.u1, q.v0, size);
    vertex(c, o + 88,  q.at - b, colour, q.u0, q.v1, size);
    vertex(c, o + 132, q.at - a, colour, q.u1, q.v1, size);
}
/* centre: the middle vertex's normal counts with a fourth component of 1, so the light's own fourth is added */
static inline uint32_t lit(const cluster* c, v4 colour, v4 n, int centre)
{
    if (centre) n.w = 1.0f;
    const v4 l = c->light[0] * sat(sum(n * c->light[1]) * (1.0f - c->share) + c->share) + c->light[2] * (n.y + 1.0f) + c->light[3];
    return tou(sat(colour.x * l.x) * 255.0f + 0.5f) << 24 | tou(sat(colour.y * l.y) * 255.0f + 0.5f) << 16 |
           tou(sat(colour.z * l.z) * 255.0f + 0.5f) << 8 | tou(sat(colour.w) * 255.0f + 0.5f);
}
/* v turned about the unit axis c->Z by the angle with sine s, cosine k */
static inline v4 turned(const cluster* c, v4 v, float s, float k)
{
    const v4 z = c->Z;
    return v * k + (z.yzxw * v.zxyw - z.zxyw * v.yzxw) * s + z * (sum(z * v) * (1.0f - k));
}
static void draw_lit(cluster* c, uint32_t i, uint8_t* o)
{
    particle q;
    particle_of(c, i, &q);
    float s, k;
    sincos_of(q.a, &s, &k);
    const v4 cx = c->flat[0], cy = c->flat[1];                       /* the camera's axes */
    const v4 rx = turned(c, xyz(c->X), s, k), ry = turned(c, xyz(c->Y), s, k);
    const v4 a = (cx * (sum(rx * cx) * q.sx) + cy * (sum(rx * cy) * q.sy)) * 0.5f;
    const v4 b = (cx * (sum(ry * cx) * q.sx) + cy * (sum(ry * cy) * q.sy)) * 0.5f;
    const float size = (q.sx + q.sy) * 0.5f;
    const v4 up = c->N * 0x1.996fa8p-4f;                             /* the corners' normals lean outwards */
    const v4 e = unit(xyz(b - a)) * 0x1.ccd20ap-1f, f = unit(xyz(a + b)) * 0x1.ccd20ap-1f;
    vertex(c, o,       q.at,         lit(c, q.colour, c->N, 1), (q.u0 + q.u1) * 0.5f, (q.v0 + q.v1) * 0.5f, size);
    vertex(c, o + 44,  q.at - a + b, lit(c, q.colour, unit(up + e), 0), q.u0, q.v0, size);
    vertex(c, o + 88,  q.at + a + b, lit(c, q.colour, unit(up + f), 0), q.u1, q.v0, size);
    vertex(c, o + 132, q.at + a - b, lit(c, q.colour, unit(up - e), 0), q.u1, q.v1, size);
    vertex(c, o + 176, q.at - a - b, lit(c, q.colour, unit(up - f), 0), q.u0, q.v1, size);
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
    p->mem = mem; p->placed = placed; p->clusters = rd(a); p->list = rd(a + 4); p->lights = rd(a + 0x60);
    for (unsigned i = 0; i < 16u; i++) p->camera[i >> 2][i & 3u] = rdf(a + 0x20 + 4u * i);
}

unsigned ds2_particles_cluster(const ds2_particles* p, uint32_t n)
{
    uint8_t* const mem = p->mem;
    const uint8_t* const record = mem + p->list + 32u * n;
    const uint32_t at = rd(record);
    if (!at || !rd(record + 4)) return 0;
    cluster c;
    uint8_t* const d = c.d = mem + at;
    c.p = p; c.mem = mem;
    const uint32_t places = rd(d + 0xC0), out = rd(d + 0xD4);
    const int32_t first = (int32_t)rd(d + 0xB8), last = (int32_t)rd(d + 0xBC);
    if (!places || places > DS2_CLUSTER_PARTICLES || !out || first < 0 || last < 0 ||
        (uint32_t)first >= places || (uint32_t)last >= places) return 0;
    const uint32_t kinds = rd(d + 0xE4);
    c.pos = mem + rd(d + 0xB0); c.birth = mem + rd(d + 0xB4);
    c.frame = curve_open(mem, rd(d + 0xEC), kinds >> 6); c.colour = curve_open(mem, rd(d + 0x108), kinds);
    c.width = curve_open(mem, rd(d + 0x10C), kinds >> 2); c.height = curve_open(mem, rd(d + 0x118), kinds >> 4);
    c.turn = curve_open(mem, rd(d + 0x124), kinds >> 8);
    c.fx = mem + rd(d + 0x110); c.fy = mem + rd(d + 0x11C);
    c.start = rd(d + 0x104) ? mem + rd(d + 0x104) : 0;
    c.angle = mem + rd(d + 0x138); c.back = mem + rd(d + 0x13C);
    c.fu = rdf(d + 0xF0); c.fv = rdf(d + 0xF4); c.across = rd(d + 0xF8); c.frames = rd(d + 0x100);
    c.now = rdf(d + 0x70); c.w = rdf(d + 0x74); c.h = rdf(d + 0x78);
    c.dt = c.now - rdf(d + 0x130);
    for (unsigned i = 0; i < 4u; i++) c.base[i] = (float)d[0x7C + i] / 255.0f;
    for (unsigned i = 0; i < 4u; i++) c.world[i] = (v4){ rdf(d + 0x40 + 4u * i), rdf(d + 0x50 + 4u * i), rdf(d + 0x60 + 4u * i), i == 3u ? 1.0f : 0.0f };
    memcpy(c.place, c.world, sizeof c.place);
    if (p->placed) for (unsigned i = 0; i < 4u; i++) { c.place[i] = (v4){ 0, 0, 0, i == 3u }; if (i < 3u) c.place[i][i] = 1.0f; }
    v4 cam[4];
    memcpy(cam, p->camera, sizeof cam);
    const float share = rdf(d + 0xD8);
    c.lit = !(share < 0.0f);
    c.share = c.lit ? share : 0.0f;
    const int upright = d[0x34] != 0, faces = d[0xDC] != 0;
    c.X = faces ? cam[0] : c.world[0];
    c.Y = faces ? upright ? (v4){ 0, 1, 0, 0 } : cam[1] : c.world[1];
    v4 z = faces ? upright ? cam[2] * (v4){ 1, 0, 1, 0 } : cam[2] : c.world[2];
    if (!(fabsf(z.x) > 0x1p-23f || fabsf(z.y) > 0x1p-23f || fabsf(z.z) > 0x1p-23f || fabsf(z.w) > 0x1p-23f)) z = (v4){ 0, 0, 1, 0 };
    c.Z = unit(xyz(z));
    c.N = xyz(c.Y.yzxw * c.X.zxyw - c.Y.zxyw * c.X.yzxw);
    c.flat[0] = c.lit ? cam[0] : c.X; c.flat[1] = c.lit ? cam[1] : c.Y;
    const int packs = c.lit || rd(d + 0x28);
    c.packed[0] = packs ? pack(c.N) : 0u; c.packed[1] = packs ? pack(c.Y) : 0u; c.packed[2] = packs ? pack(c.X) : 0u;
    if (c.lit) {
        const uint32_t l = rd(d + 0xE8);
        c.light[0] = (v4){ 1, 1, 1, 1 }; c.light[1] = (v4){ 0, 0, 1, 0 };        /* the program's own default */
        c.light[2] = (v4){ 0, 0, 0, 0 }; c.light[3] = (v4){ 0.5f, 0.5f, 0.5f, 1.0f };
        if (p->lights && l < 64u) for (unsigned i = 0; i < 4u; i++) c.light[i] = rdv(mem + p->lights + 64u * l + 16u * i);
    }
    /* the order: as they lie in the ring, or far ones first */
    place order[DS2_CLUSTER_PARTICLES];
    unsigned count = 0;
    const int sorted = d[0xD0] != 0;
    for (uint32_t i = sorted && first > last ? 0u : (uint32_t)first, left = first > last ? places - (uint32_t)first + (uint32_t)last + 1u : (uint32_t)(last - first) + 1u; left; left--) {
        order[count].i = (uint16_t)i;
        if (sorted) {
            const v4 q = rdv(c.pos + 16u * i);
            const v4 r = xyz(c.place[0] * q.x + c.place[1] * q.y + c.place[2] * q.z + c.place[3] * q.w - cam[3]);
            order[count].key = sum(r * r);
        }
        count++;
        if (sorted && first > last && i == (uint32_t)last) i = (uint32_t)first;
        else if (++i == places) i = 0;
    }
    if (sorted) sort_far(order, count);
    uint8_t* o = mem + out;
    if (c.lit) for (unsigned i = 0; i < count; i++, o += 220) draw_lit(&c, order[i].i, o);
    else for (unsigned i = 0; i < count; i++, o += 176) draw_flat(&c, order[i].i, o);
    memcpy(d + 0x130, d + 0x70, 4);
    return count;
}
