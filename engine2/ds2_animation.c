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
 * one place: on every level only its neighbours count, so 20-30 numbers of the block are read. Which ones is the same for all
 * channels of a block: a plan is made once, each channel's numbers are fetched in one pass over its bits, and four channels
 * at a time are put together. What comes out for a frame of a block is kept: the next pictures lie between the same two
 * frames, and characters of a kind play the same animation. */
#include "ds2_animation.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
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
/* ---- wavelets: the numbers of a block that places a .. a+n-1 (n <= 2) depend on ---- */
#define PLAN 80u
typedef struct {
    unsigned size, a, n, steps, first, last, count;
    struct { unsigned half, first, last, from; int before; } step[12];     /* fine to coarse; from: its numbers in index[] */
    uint16_t index[PLAN];                                                  /* rising */
} plan;
static void plan_make(plan* p, unsigned size, unsigned a, unsigned n)
{
    p->size = size; p->a = a; p->n = n; p->steps = 0;
    unsigned first = a, last = a + n - 1u;
    for (unsigned m = size >> 1; m >= 8u; m >>= 1, p->steps++) {
        p->step[p->steps].half = m; p->step[p->steps].first = first; p->step[p->steps].last = last;
        first >>= 1; last = (last + 1u) >> 1; if (last > m - 1u) last = m - 1u;
    }
    p->first = first; p->last = last; p->count = 8u;
    for (unsigned i = 0; i < 8u; i++) p->index[i] = (uint16_t)i;
    for (unsigned k = p->steps; k--;) {
        const unsigned m = p->step[k].half;
        p->step[k].from = p->count; p->step[k].before = first != 0u;
        if (first) p->index[p->count++] = (uint16_t)(m + first - 1u);
        for (unsigned i = first; i <= last; i++) p->index[p->count++] = (uint16_t)(m + i);
        first = p->step[k].first; last = p->step[k].last;
    }
}
/* Four channels at once: num[i][c] is number index[i] of channel c. */
static void plan_run(const plan* p, const v4* num, v4 out[2])
{
    /* place j of the eight coarsest is the sum of coarse[j][i] * number i */
    static const float coarse[8][8] = {
        { 1, -0.5f, -0.5f, 0, -0.5f, 0, 0, 0 },               { 1, -0.25f, 0.0625f, -0.0625f, 0.625f, -0.125f, 0, 0 },
        { 1, 0, 0.625f, -0.125f, -0.25f, -0.25f, 0, 0 },      { 1, 0.25f, 0.1875f, -0.1875f, -0.125f, 0.75f, -0.125f, 0 },
        { 1, 0.5f, -0.25f, -0.25f, 0, -0.25f, -0.25f, 0 },    { 1, 0.5f, -0.25f, 0.25f, 0, -0.125f, 0.75f, -0.125f },
        { 1, 0.5f, -0.25f, 0.75f, 0, 0, -0.25f, -0.25f },     { 1, 0.5f, -0.25f, 0.75f, 0, 0, -0.25f, 0.75f } };
    v4 v[8], w[8];
    unsigned first = p->first, last = p->last;
    for (unsigned j = first; j <= last; j++) {
        v4 l = num[0];
        for (unsigned i = 1; i < 8u; i++) l += num[i] * coarse[j][i];
        v[j - first] = l;
    }
    for (unsigned s = p->steps; s--;) {
        const unsigned m = p->step[s].half, f = p->step[s].first, e = p->step[s].last;
        const v4* const d = num + p->step[s].from + (p->step[s].before ? 1u : 0u);      /* d[i - first]: the detail at i */
        for (unsigned i = first; i <= last; i++)
            v[i - first] -= i ? (d[(int)(i - first) - 1] + d[i - first]) * 0.25f : d[0] * 0.5f;
        for (unsigned x = f; x <= e; x++) {
            const unsigned i = x >> 1, k = i - first;
            w[x - f] = !(x & 1u) ? v[k] : i < m - 1u ? d[k] + (v[k] + v[k + 1u]) * 0.5f : d[k] + v[k];
        }
        memcpy(v, w, sizeof v);
        first = f; last = e;
    }
    out[0] = v[0]; out[1] = p->n > 1u ? v[1] : v[0];
}
/* Channels 0 .. n-1 of one block at the places a, a+1 (`two`), each wavelet-packed: numbers kept whole, a bit for every other
 * one, set where it is about zero, then those that are not, in the channel's own number of bits. */
static int wavelets(const format* f, const uint8_t* data, unsigned n, unsigned a, int two, float (*out)[2])
{
    if (f->size < 8u || (f->size & (f->size - 1u)) || f->kept > f->size) return 0;
    static _Thread_local plan p;
    if (p.size != f->size || p.a != a || p.n != (two ? 2u : 1u)) {
        p.size = 0;
        if (f->size > 4096u || a + (two ? 1u : 0u) >= f->size) return 0;
        plan_make(&p, f->size, a, two ? 2u : 1u);
    }
    v4 num[PLAN], got[2];
    const v4 zero = { 0, 0, 0, 0 };
    if (n & 3u) for (unsigned i = 0; i < p.count; i++) num[i] = zero;
    for (unsigned i = 0; i < n; i++) {
        const unsigned b = f->bits[i], lane = i & 3u;
        if (!b || b > 16u) return 0;
        const float scale = rdf(f->scale + 4u * i), base = rdf(f->offset + 4u * i), step = scale / (float)(1u << b);
        const unsigned count = (((f->size - f->kept) * b + 7u) >> 3 << 3) / b;
        const uint8_t *const mask = data + 4u * f->kept, *const codes = mask + ((count + 7u) >> 3);
        const float z = (float)(1u << b) * -base / scale;               /* the code of zero */
        uint32_t none = z > 0.0f ? z < 65536.0f ? (uint32_t)z : 65535u : 0u;
        if (none == 1u << b) none--;
        const float rest = ((float)none + 0.5f) * step + base;
        unsigned k = 0, word = 0, set = 0;                              /* set: bits set in the words before `word` */
        for (; k < p.count && p.index[k] < f->kept; k++) num[k][lane] = le(data + 4u * p.index[k]);
        uint64_t bits;
        memcpy(&bits, mask, 8);
        for (; k < p.count; k++) {
            const unsigned at = p.index[k] - f->kept, w = at >> 6;
            while (word < w) { set += (unsigned)__builtin_popcountll(bits); word++; memcpy(&bits, mask + 8u * word, 8); }
            if (bits >> (at & 63u) & 1u) { num[k][lane] = rest; continue; }
            const unsigned code = at - set - (unsigned)__builtin_popcountll(bits & (((uint64_t)1 << (at & 63u)) - 1u));
            num[k][lane] = ((float)bits_at(codes, code * b, b) + 0.5f) * step + base;
        }
        const unsigned done = 64u * word;
        set += ones(mask + 8u * word, count > done ? count - done : 0u);
        data += (count + 32u * f->kept + (count - set) * b + 7u) >> 3;
        if (lane == 3u || i + 1u == n) {
            plan_run(&p, num, got);
            for (unsigned c = 0; c <= lane; c++) { out[i - lane + c][0] = got[0][c]; out[i - lane + c][1] = got[1][c]; }
        }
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

/* ---- frames already unpacked ----
 * Shared by the threads that run jobs. An entry belongs to a block's address and place in it; a number made of the block's head,
 * of its middle and of the channels' format says whether the memory still holds the same animation. */
#define FRAMES   128u
#define FRAME_CH 384u
typedef struct {
    _Atomic int busy;                /* taken by whoever finds it 0; nobody waits */
    const uint8_t* data; uint64_t mark; uint32_t at, n, kind; int two;
    float v[FRAME_CH][2];
} frame;
static frame s_frame[FRAMES];
static _Atomic uint32_t s_kept_hits, s_kept_misses;
static int keeps(void)
{
    static _Atomic int on = -1;
    int v = atomic_load_explicit(&on, memory_order_relaxed);
    if (v < 0) { const char* const e = getenv("DES_ANIM_KEEP"); v = !(e && e[0] == '0'); atomic_store(&on, v); }
    return v;
}
static uint64_t stir(uint64_t h, const uint8_t* p, unsigned n)
{
    uint64_t v;
    for (; n >= 8u; n -= 8u, p += 8) { memcpy(&v, p, 8); h = (h ^ v) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    return h;
}
void ds2_animation_kept(uint32_t out[2]) { out[0] = atomic_load(&s_kept_hits); out[1] = atomic_load(&s_kept_misses); }

static int unpack(const format* f, const uint8_t* data, unsigned kind, unsigned n, unsigned here, unsigned at, int two, float (*out)[2])
{
    if (!n) return 1;
    if (!keeps() || n > FRAME_CH || n < 8u) return kind == 3u ? wavelets(f, data, n, at, two, out) : differences(f, data, n, here, at, two, out);
    uint64_t mark = stir((uint64_t)f->size << 32 | f->kept << 16 | here, data, 64);
    mark = stir(mark, f->bits, n & ~7u);
    mark = stir(mark, f->offset, 4u * n & ~7u);
    mark = stir(mark, f->scale, 4u * n & ~7u);
    const uint64_t where = ((uint64_t)(uintptr_t)data >> 2) * 0x9E3779B97F4A7C15ull + at * 0x632BE5ABull;
    frame* const k = &s_frame[(where >> 40) % FRAMES];
    if (!atomic_exchange_explicit(&k->busy, 1, memory_order_acquire)) {
        const int same = k->data == data && k->mark == mark && k->at == at && k->n == n && k->kind == kind && k->two >= two;
        if (same) memcpy(out, k->v, n * sizeof *out);
        atomic_store_explicit(&k->busy, 0, memory_order_release);
        if (same) { atomic_fetch_add_explicit(&s_kept_hits, 1u, memory_order_relaxed); return 1; }
    }
    if (!(kind == 3u ? wavelets(f, data, n, at, two, out) : differences(f, data, n, here, at, two, out))) return 0;
    atomic_fetch_add_explicit(&s_kept_misses, 1u, memory_order_relaxed);
    if (!atomic_exchange_explicit(&k->busy, 1, memory_order_acquire)) {
        k->data = data; k->mark = mark; k->at = at; k->n = n; k->kind = kind; k->two = two;
        memcpy(k->v, out, n * sizeof *out);
        atomic_store_explicit(&k->busy, 0, memory_order_release);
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
    const unsigned here = waves ? f.size : block + f.size > all ? all - block : f.size;
    if (!unpack(&f, piece(s, 2), s->kind, moving, here, at, inside, now)) return 0;
    if (!inside) {
        const unsigned b2 = (s->frame + 1u) / f.size * f.size;
        if (!unpack(&f, piece(s, 3), s->kind, moving, waves ? f.size : b2 + f.size > all ? all - b2 : f.size, 0, 0, next)) return 0;
    }
    const float u = s->part, r = 1.0f - u;
    static _Thread_local float value[CHANNELS];
    if (inside) for (unsigned i = 0; i < moving; i++) value[i] = now[i][0] * r + now[i][1] * u;
    else        for (unsigned i = 0; i < moving; i++) value[i] = now[i][0] * r + next[i][0] * u;
    const float* v = value;
#define MOVING() (*v++)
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
