/* See ds2_animation.h. Guest memory is big-endian, the packed animation data little-endian.
 *
 * A combine job: 0x08 reference pose, 0x0C weight below which it fills in, 0x10 parents (or 0: the pose stays local), 0x14 bones,
 *   0x18 float slots, 0x1C inputs of 192 bytes, 0x20 how many, 0x2C where the pose goes, 0x30 where the floats go.
 * Its input: 0 frame, 4 part of the way to the next, 8 weight, 0x10 track -> bone, 0x14 how many, 0x18 the same for floats, 0x1C,
 *   0x20 byte 1: added on top, 0x24 kind, 0x28 pieces of 12 bytes {address, size, byte: where it starts}, 0xA0 how many,
 *   0xA4 weight of each track, a byte, 0xAC of each float.
 * A sample job: 0x08 inputs of 160 bytes, 0x0C how many. Its input: 0 frame, 4 part, 8 tracks, 0x0C floats, 0x10 kind,
 *   0x14 pieces, 0x8C how many, 0x90 where the pose goes, 0x94 the floats.
 * A pose is a transform of 48 bytes for each bone: position, turn (a quaternion), scale.
 *
 * Kinds: 1 whole poses, 2 differences, 3 wavelets. For 2 and 3 the pieces are the animation's head, its constant part, the
 * block of the frame and, when the next frame is in another block, that one. Every number that moves is a channel, packed
 * block by block. The SPU unpacked a channel's whole block to use one or two numbers of it. A wavelet can be asked for
 * one place: on every level only its neighbours count, so 20-30 numbers of the block are read. */
#include "ds2_animation.h"
#include <math.h>
#include <string.h>

typedef float v4 __attribute__((ext_vector_type(4)));
typedef uint8_t u8x16 __attribute__((ext_vector_type(16)));
typedef struct { v4 t, q, s; } bone;
#define BONES    512u
#define FLOATS   256u
#define CHANNELS 4096u

static inline uint32_t rd(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline float rdf(const uint8_t* p) { const uint32_t v = rd(p); float f; memcpy(&f, &v, 4); return f; }
/* where track i goes: no map = track i is bone i */
static inline int to(const uint8_t* map, unsigned i) { return map ? (int16_t)(map[2u * i] << 8 | map[2u * i + 1u]) : (int)i; }
static inline float le(const uint8_t* p) { float f; memcpy(&f, p, 4); return f; }
static inline void wrf(uint8_t* p, float f) { uint32_t v; memcpy(&v, &f, 4); v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline v4 swap(v4 a) { u8x16 b; memcpy(&b, &a, 16); b = __builtin_shufflevector(b, b, 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12); memcpy(&a, &b, 16); return a; }
static inline v4 rdv(const uint8_t* p) { v4 a; memcpy(&a, p, 16); return swap(a); }
static inline void wrv(uint8_t* p, v4 a) { a = swap(a); memcpy(p, &a, 16); }
static inline bone rdb(const uint8_t* p) { return (bone){ rdv(p), rdv(p + 16), rdv(p + 32) }; }
static inline float dot3(v4 a, v4 b) { const v4 c = a * b; return c.x + c.y + c.z; }
static inline float dot4(v4 a, v4 b) { const v4 c = a * b; return c.x + c.y + c.z + c.w; }
static inline v4 cross(v4 a, v4 b) { return a.yzxw * b.zxyw - a.zxyw * b.yzxw; }
static inline v4 unit(v4 a) { const float l = dot4(a, a); return l > 0.0f ? a * (1.0f / sqrtf(l)) : (v4){ 0, 0, 0, 0 }; }
static inline v4 rotated(v4 q, v4 a) { return (a * (q.w * q.w - 0.5f) + q * dot3(q, a) + cross(q, a) * q.w) * 2.0f; }
static inline v4 product(v4 a, v4 b) { v4 r = b * a.w + a * b.w + cross(a, b); r.w = a.w * b.w - dot3(a, b); return r; }

/* ---- channels ---- */
typedef struct { const uint8_t *offset, *scale, *bits; unsigned most, kept, size; } format;     /* size: numbers in a block */

/* n bits at place `at` of a little-endian stream; n <= 16 */
static inline uint32_t bits_at(const uint8_t* p, uint32_t at, unsigned n)
{
    uint32_t v; memcpy(&v, p + (at >> 3), 4);
    return v >> (at & 7u) & ((1u << n) - 1u);
}
static inline unsigned ones(const uint8_t* p, unsigned n)               /* set bits among the first n */
{
    unsigned c = 0;
    uint64_t v;
    for (; n >= 64u; n -= 64u, p += 8) { memcpy(&v, p, 8); c += (unsigned)__builtin_popcountll(v); }
    if (n) { v = 0; memcpy(&v, p, (n + 7u) >> 3); c += (unsigned)__builtin_popcountll(v & (((uint64_t)1 << n) - 1u)); }
    return c;
}
typedef struct { const uint8_t *raw, *mask, *codes; unsigned kept, bits; float step, base, rest; } packed;

static inline float number(const packed* c, unsigned k)
{
    if (k < c->kept) return le(c->raw + 4u * k);
    k -= c->kept;
    if (c->mask[k >> 3] >> (k & 7u) & 1u) return c->rest;
    return ((float)bits_at(c->codes, (k - ones(c->mask, k)) * c->bits, c->bits) + 0.5f) * c->step + c->base;
}
/* The numbers a .. a+n-1 (n <= 2) of a block whose wavelet is c. */
static void wavelet(const packed* c, unsigned size, unsigned a, unsigned n, float out[2])
{
    static const v4 low[8] = { { 1, 1, 1, 1 }, { -0.5f, -0.25f, 0, 0.25f }, { -0.5f, 0.0625f, 0.625f, 0.1875f }, { 0, -0.0625f, -0.125f, -0.1875f },
                               { -0.5f, 0.625f, -0.25f, -0.125f }, { 0, -0.125f, -0.25f, 0.75f }, { 0, 0, 0, -0.125f }, { 0, 0, 0, 0 } };
    static const v4 high[8] = { { 1, 1, 1, 1 }, { 0.5f, 0.5f, 0.5f, 0.5f }, { -0.25f, -0.25f, -0.25f, -0.25f }, { -0.25f, 0.25f, 0.75f, 0.75f },
                                { 0, 0, 0, 0 }, { -0.25f, -0.125f, 0, 0 }, { -0.25f, 0.75f, -0.25f, -0.25f }, { 0, -0.125f, -0.25f, 0.75f } };
    struct { unsigned half, first, last; } step[12];
    unsigned steps = 0, first = a, last = a + n - 1u;
    for (unsigned m = size >> 1; m >= 8u; m >>= 1, steps++) {
        step[steps].half = m; step[steps].first = first; step[steps].last = last;
        first >>= 1; last = (last + 1u) >> 1; if (last > m - 1u) last = m - 1u;
    }
    float v[8], w[8];
    {   /* the eight coarsest numbers */
        v4 l = { 0, 0, 0, 0 }, h = l;
        for (unsigned i = 0; i < 8u; i++) { const float k = number(c, i); l += low[i] * k; h += high[i] * k; }
        float all[8]; memcpy(all, &l, 16); memcpy(all + 4, &h, 16);
        for (unsigned i = first; i <= last; i++) v[i - first] = all[i];
    }
    while (steps--) {
        const unsigned m = step[steps].half, f = step[steps].first, e = step[steps].last;
        float d[8];                                                     /* d[i] is the detail first - 1 + i */
        d[0] = first ? number(c, m + first - 1u) : 0.0f;
        for (unsigned i = first; i <= last; i++) d[i - first + 1u] = number(c, m + i);
        for (unsigned i = first; i <= last; i++) v[i - first] -= i ? 0.25f * (d[i - first] + d[i - first + 1u]) : 0.5f * d[1];
        for (unsigned x = f; x <= e; x++) {
            const unsigned i = x >> 1, k = i - first;
            w[x - f] = !(x & 1u) ? v[k] : i < m - 1u ? d[k + 1u] + 0.5f * (v[k] + v[k + 1u]) : d[k + 1u] + v[k];
        }
        memcpy(v, w, sizeof v);
        first = f; last = e;
    }
    out[0] = v[0]; out[1] = v[1];
}
/* Channels 0 .. n-1 of one block at the places a, a+1 (`two`), each wavelet-packed: numbers kept whole, a bit for every other
 * one, set where it is about zero, then those that are not, in the channel's own number of bits. */
static int wavelets(const format* f, const uint8_t* data, unsigned n, unsigned a, int two, float (*out)[2])
{
    if (f->size < 8u || (f->size & (f->size - 1u)) || f->kept > f->size) return 0;
    for (unsigned i = 0; i < n; i++) {
        const unsigned b = f->bits[i];
        if (!b || b > 16u) return 0;
        const float scale = rdf(f->scale + 4u * i), base = rdf(f->offset + 4u * i);
        const unsigned count = (((f->size - f->kept) * b + 7u) >> 3 << 3) / b;
        packed c = { data, data + 4u * f->kept, 0, f->kept, b, scale / (float)(1u << b), base, 0.0f };
        c.codes = c.mask + ((count + 7u) >> 3);
        const float z = (float)(1u << b) * -base / scale;               /* the code of zero */
        uint32_t zero = z > 0.0f ? z < 65536.0f ? (uint32_t)z : 65535u : 0u;
        if (zero == 1u << b) zero--;
        c.rest = ((float)zero + 0.5f) * c.step + base;
        wavelet(&c, f->size, a, two ? 2u : 1u, out[i]);
        data += (count + 32u * f->kept + (count - ones(c.mask, count)) * b + 7u) >> 3;
    }
    return 1;
}
/* The same for the other packing: a number is the sum of the ones before it. `here`: numbers in this block. */
static int differences(const format* f, const uint8_t* data, unsigned n, unsigned here, unsigned a, int two, float (*out)[2])
{
    if (f->kept > here || a + (two ? 1u : 0u) >= here) return 0;
    for (unsigned i = 0; i < n; i++) {
        const unsigned b = f->bits[i];
        if (!b || b > 16u) return 0;
        const float base = rdf(f->offset + 4u * i), step = rdf(f->scale + 4u * i) / (float)(1u << b);
        float sum = 0.0f;
        for (unsigned k = 0; k <= a + (two ? 1u : 0u); k++) {
            sum += k < f->kept ? le(data + 4u * k) : ((float)bits_at(data + 4u * f->kept, (k - f->kept) * b, b) + 0.5f) * step + base;
            if (k == a) out[i][0] = sum;
        }
        out[i][1] = sum;
        data += 4u * f->kept + (((here - f->kept) * b + 7u) >> 3);
    }
    return 1;
}

/* ---- one animation at one time ---- */
typedef struct { uint8_t* mem; const uint8_t* pieces; unsigned count, kind, frame, tracks, floats; float part; } sample;

static inline const uint8_t* piece(const sample* s, unsigned i)
{
    const uint8_t* const p = s->pieces + 12u * i;
    return s->mem + rd(p) + p[8];
}
static int take_whole(const sample* s, bone* pose, float* floats)
{
    const uint8_t* const head = s->mem + rd(s->pieces);
    const unsigned tracks = rd(head + 16), all = rd(head + 20);
    if (tracks && s->tracks) {
        const uint8_t *a = s->mem + rd(s->pieces + 12), *b = a + 48u * tracks;
        for (unsigned i = 0; i < s->tracks; i++, a += 48, b += 48) {
            const bone x = rdb(a), y = rdb(b);
            pose[i].t = x.t * (1.0f - s->part) + y.t * s->part;
            pose[i].s = x.s * (1.0f - s->part) + y.s * s->part;
            pose[i].q = unit(x.q * (1.0f - s->part) + y.q * (dot4(x.q, y.q) < 0.0f ? -s->part : s->part));
        }
    }
    if (all && s->floats) {
        const uint8_t* const a = piece(s, tracks ? 2u : 1u);
        for (unsigned i = 0; i < s->floats; i++) floats[i] = rdf(a + 4u * i) * (1.0f - s->part) + rdf(a + 4u * (all + i)) * s->part;
    }
    return 1;
}
static int take_packed(const sample* s, bone* pose, float* floats)
{
    static _Thread_local float now[CHANNELS][2], next[CHANNELS][2];
    const int waves = s->kind == 3u;
    const uint8_t *const head = s->mem + rd(s->pieces), *const fixed = s->mem + rd(s->pieces + 12);
    const uint8_t* const masks = fixed + rd(head + (waves ? 64 : 72));
    const uint8_t* still = fixed + rd(head + (waves ? 68 : 80));
    const format f = { fixed + rd(head + 52), fixed + rd(head + 56), fixed + rd(head + 60), head[44], head[45], rd(head + 40) };
    const unsigned all = rd(head + 36);
    if (!f.size || s->count < 3u) return 0;
    unsigned moving = 0;
    for (unsigned i = 0; i < s->tracks; i++) moving += (unsigned)__builtin_popcount((masks[2u * i] << 8 | masks[2u * i + 1u]) >> 6);
    for (unsigned i = 0; i < s->floats; i++) moving += !(masks[2u * (s->tracks + i)] | masks[2u * (s->tracks + i) + 1u]);
    if (moving > CHANNELS) return 0;
    const unsigned at = s->frame % f.size, block = s->frame - at;
    const int inside = s->count == 3u;                                  /* the next frame is in the same block */
    if (inside && at + 1u >= f.size) return 0;
    if (waves) {
        if (!wavelets(&f, piece(s, 2), moving, at, inside, now)) return 0;
        if (!inside && !wavelets(&f, piece(s, 3), moving, 0, 0, next)) return 0;
    } else {
        const unsigned here = block + f.size > all ? all - block : f.size, b2 = (s->frame + 1u) / f.size * f.size;
        if (!differences(&f, piece(s, 2), moving, here, at, inside, now)) return 0;
        if (!inside && !differences(&f, piece(s, 3), moving, b2 + f.size > all ? all - b2 : f.size, 0, 0, next)) return 0;
    }
    const float(*c)[2] = (const float(*)[2])now, (*d)[2] = (const float(*)[2])next;
    const float u = s->part, r = 1.0f - u;
#define MOVING() (inside ? (c++, c[-1][0] * r + c[-1][1] * u) : (c++, d++, c[-1][0] * r + d[-1][0] * u))
#define STILL()  (still += 4, rdf(still - 4))
#define EITHER(bit) (m & (bit) ? MOVING() : STILL())
    for (unsigned i = 0; i < s->tracks; i++) {
        const unsigned kinds = masks[2u * i + 1u], m = (unsigned)(masks[2u * i] << 8 | masks[2u * i + 1u]) >> 6;
        bone b = { { 0, 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1, 1 } };
        if ((kinds & 3u) != 2u) { b.t.x = EITHER(4u); b.t.y = EITHER(2u); b.t.z = EITHER(1u); }
        if ((kinds >> 2 & 3u) != 2u) {
            b.q.x = EITHER(64u); b.q.y = EITHER(32u); b.q.z = EITHER(16u); b.q.w = EITHER(8u);
            if (fabsf(b.q.w) == 2.0f) {                                 /* left out, only its sign is there */
                const float l = dot3(b.q, b.q), w = l < 1.0f ? sqrtf(1.0f - l) : 0.0f;
                b.q.w = b.q.w > 0.0f ? w : -w;
            }
        }
        if ((kinds >> 4 & 3u) != 2u) { b.s.x = EITHER(512u); b.s.y = EITHER(256u); b.s.z = EITHER(128u); }
        pose[i] = b;
    }
    for (unsigned i = 0; i < s->floats; i++)
        floats[i] = masks[2u * (s->tracks + i)] | masks[2u * (s->tracks + i) + 1u] ? STILL() : MOVING();
    return 1;
}
static int take(const sample* s, bone* pose, float* floats)
{
    if (s->tracks > BONES || s->floats > FLOATS) return 0;
    return s->kind == 1u ? take_whole(s, pose, floats) : s->kind == 2u || s->kind == 3u ? take_packed(s, pose, floats) : 0;
}

/* ---- the jobs ---- */
/* Tracks that are needed: up to the last one that has a bone and a weight. */
static unsigned needed(const uint8_t* map, const uint8_t* weights, unsigned n, unsigned bones)
{
    while (n && !(to(map, n - 1u) >= 0 && (unsigned)to(map, n - 1u) < bones && (!weights || weights[n - 1u]))) n--;
    return n;
}
int ds2_animation_combine(uint8_t* mem, const uint8_t* job)
{
    static _Thread_local bone pose[BONES], track[BONES];
    static _Thread_local float weight[BONES], floats[FLOATS], floatw[FLOATS], ftrack[FLOATS];
    const uint32_t inputs = rd(job + 0x20), at = rd(job + 0x1C), reference = rd(job + 0x08), parents = rd(job + 0x10);
    const unsigned bones = rd(job + 0x14), slots = rd(job + 0x18);
    const float least = rdf(job + 0x0C);
    if (!inputs || bones > BONES || slots > FLOATS) return 0;
    for (uint32_t k = 0; k < inputs; k++) {
        const unsigned kind = rd(mem + at + 192u * k + 0x24);
        if (kind != 1u && kind != 2u && kind != 3u) return 0;
    }
    memset(pose, 0, bones * sizeof *pose); memset(weight, 0, bones * sizeof *weight);
    memset(floats, 0, slots * sizeof *floats); memset(floatw, 0, slots * sizeof *floatw);
    int settled = 0;
    for (uint32_t k = 0; k < inputs; k++) {
        const uint8_t* const in = mem + at + 192u * k;
        const float w = rdf(in + 8);
        const int above = in[0x20] == 1u, used = w > 0x1p-23f;
        const uint8_t *const map = rd(in + 0x10) ? mem + rd(in + 0x10) : 0, *const fmap = rd(in + 0x18) ? mem + rd(in + 0x18) : 0;
        const uint8_t *const tw = rd(in + 0xA4) ? mem + rd(in + 0xA4) : 0, *const fw = rd(in + 0xAC) ? mem + rd(in + 0xAC) : 0;
        sample s = { mem, in + 0x28, rd(in + 0xA0), rd(in + 0x24), rd(in), 0, 0, rdf(in + 4) };
        if (used) {
            s.tracks = needed(map, tw, rd(in + 0x14), bones);
            s.floats = needed(fmap, fw, rd(in + 0x1C), slots);
            if (!take(&s, track, ftrack)) return 0;                     /* nothing has been written yet */
            if (!in[0x20]) for (unsigned i = 0; i < s.tracks; i++) {
                const int b = to(map, i);
                if (b < 0 || (unsigned)b >= bones) continue;
                const float a = tw ? w * ((float)tw[i] * 0x1.0101p-8f) : w;
                pose[b].t += track[i].t * a; pose[b].s += track[i].s * a;
                pose[b].q += track[i].q * (dot4(pose[b].q, track[i].q) < 0.0f ? -a : a);
                weight[b] += a;
            }
            for (unsigned i = 0; i < s.floats; i++) {
                const int b = to(fmap, i);
                if (b < 0 || (unsigned)b >= slots) continue;
                const float a = fw ? w * ((float)fw[i] * 0x1.0101p-8f) : w;
                floats[b] += ftrack[i] * a; floatw[b] += a;
            }
        }
        if ((k + 1u == inputs && !in[0x20]) || (above && !settled)) {   /* the sum is complete: fill in and divide */
            for (unsigned b = 0; b < bones; b++) {
                if (reference && !(weight[b] > least)) {
                    const bone r = rdb(mem + reference + 48u * b);
                    const float a = least - weight[b];
                    pose[b].t += r.t * a; pose[b].s += r.s * a;
                    pose[b].q += r.q * (dot4(pose[b].q, r.q) < 0.0f ? -a : a);
                    weight[b] += a;
                }
                const float o = weight[b] != 0.0f ? 1.0f / weight[b] : 0.0f;
                pose[b].t *= o; pose[b].s *= o; pose[b].q = unit(pose[b].q);
            }
            for (unsigned i = 0; i < slots; i++) floats[i] /= floatw[i] > 0.0f ? floatw[i] : 1.0f;
            settled = 1;
        }
        if (used && above) for (unsigned i = 0; i < s.tracks; i++) {
            const int b = to(map, i);
            if (b < 0 || (unsigned)b >= bones) continue;
            const float a = tw ? w * ((float)tw[i] * 0x1.0101p-8f) : w;
            const bone x = track[i], y = pose[b];
            const v4 q = product(x.q, y.q);
            pose[b].t = (x.t + rotated(x.q, y.t)) * a + y.t * (1.0f - a);
            pose[b].s = x.s * y.s * a + y.s * (1.0f - a);
            pose[b].q = unit(y.q * (1.0f - a) + q * (dot4(y.q, q) < 0.0f ? -a : a));
        }
    }
    if (parents) for (unsigned b = 0; b < bones; b++) {
        const int p = to(mem + parents, b);
        if (p < 0 || (unsigned)p >= bones) continue;
        const bone l = pose[b], up = pose[p];
        pose[b].t = up.t + rotated(up.q, l.t); pose[b].s = up.s * l.s; pose[b].q = product(up.q, l.q);
    }
    uint8_t* const out = mem + rd(job + 0x2C);
    for (unsigned b = 0; b < bones; b++) { wrv(out + 48u * b, pose[b].t); wrv(out + 48u * b + 16, pose[b].q); wrv(out + 48u * b + 32, pose[b].s); }
    for (unsigned i = 0; i < slots; i++) wrf(mem + rd(job + 0x30) + 4u * i, floats[i]);
    return 1;
}
int ds2_animation_sample(uint8_t* mem, const uint8_t* job)
{
    static _Thread_local bone track[BONES];
    static _Thread_local float floats[FLOATS];
    const uint32_t n = rd(job + 0x0C), at = rd(job + 0x08);
    for (uint32_t k = 0; k < n; k++) {
        const uint8_t* const in = mem + at + 160u * k;
        const sample s = { mem, in + 0x14, rd(in + 0x8C), rd(in + 0x10), rd(in), rd(in + 8), rd(in + 0x0C), rdf(in + 4) };
        if (!take(&s, track, floats)) return 0;                         /* the old program then does them all again */
        uint8_t* const out = mem + rd(in + 0x90);
        for (unsigned i = 0; i < s.tracks; i++) { wrv(out + 48u * i, track[i].t); wrv(out + 48u * i + 16, track[i].q); wrv(out + 48u * i + 32, track[i].s); }
        for (unsigned i = 0; i < s.floats; i++) wrf(mem + rd(in + 0x94) + 4u * i, floats[i]);
    }
    return 1;
}
