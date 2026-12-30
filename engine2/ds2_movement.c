/* See ds2_movement.h.
 *
 * An entry of the list, 32 bytes: +0 the group, +4 its movement, +8 the weight over time, +12 the air resistance over
 * time (addresses, 0 = none), +16 the size of a particle.
 * A group: +112 the time now, +144 and +160 the box (written here), +176 the positions, +180 the times of birth,
 * +184 first and +188 last living particle (they go round the end), +192 how many places there are.
 * A movement: +4 the speeds, +8 the time of the last step, +12 and +16 the heads of the two curves (resistance,
 * weight; only +12 of a head, the number of points, matters), +32 a steady acceleration, +48 how much the wind counts.
 * A curve: the times of its points, then their values. Positions and speeds are four floats a particle. */
#include "ds2_movement.h"
#include <math.h>
#include <string.h>

typedef float v4 __attribute__((vector_size(16)));
typedef uint8_t b16 __attribute__((vector_size(16)));
typedef struct { uint32_t n; float at[16], value[16]; } curve;

enum { POINTS = 16, PARTICLES = 300 };

static inline uint32_t word(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline float real(const uint8_t* p) { const uint32_t v = word(p); float f; memcpy(&f, &v, 4); return f; }
static inline void put(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline v4 turn(v4 v) { return (v4)__builtin_shufflevector((b16)v, (b16)v, 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12); }
static inline v4 get4(const uint8_t* p) { v4 v; memcpy(&v, p, 16); return turn(v); }
static inline void put4(uint8_t* p, v4 v) { v = turn(v); memcpy(p, &v, 16); }
static inline v4 pick(v4 a, v4 b, int32_t __attribute__((vector_size(16))) which) { return (v4)(((b16)a & (b16)which) | ((b16)b & ~(b16)which)); }
static inline v4 lesser(v4 a, v4 b) { return pick(b, a, a > b); }
static inline v4 greater(v4 a, v4 b) { return pick(b, a, b > a); }

static void curve_read(curve* c, const uint8_t* p, uint32_t n)
{
    c->n = n;
    for (uint32_t i = 0; i < n; i++) { c->at[i] = real(p + 4 * i); c->value[i] = real(p + 4 * (n + i)); }
}

static float curve_at(const curve* c, float t)
{
    uint32_t i = c->n;
    while (i && c->at[i - 1] > t) i--;
    if (!i) return c->value[0];
    if (i == c->n) return c->value[i - 1];
    const float part = (t - c->at[i - 1]) / (c->at[i] - c->at[i - 1]);
    return (1.0f - part) * c->value[i - 1] + part * c->value[i];
}

/* The parts of an entry; 0 = it does not move now. */
typedef struct { uint8_t *group, *move, *place, *speed; const uint8_t *birth, *weight, *air; uint32_t weights, airs, first, last, places; } parts;

static int open_entry(uint8_t* mem, const uint8_t* e, parts* p)
{
    const uint32_t group = word(e), move = word(e + 4);
    if (!group || !move) return 0;
    p->group = mem + group; p->move = mem + move;
    const uint32_t place = word(p->group + 176), speed = word(p->move + 4), birth = word(p->group + 180);
    const uint32_t air = word(p->move + 12), weight = word(p->move + 16);
    p->places = word(p->group + 192); p->first = word(p->group + 184); p->last = word(p->group + 188);
    if (!p->places || !place || !speed || (int32_t)p->first < 0) return 0;
    p->place = mem + place; p->speed = mem + speed; p->birth = mem + birth;
    p->weights = weight ? word(mem + weight + 12) : 0; p->airs = air ? word(mem + air + 12) : 0;
    p->weight = weight && word(e + 8) ? mem + word(e + 8) : 0;
    p->air = air && word(e + 12) ? mem + word(e + 12) : 0;
    /* -1: a shape that this code does not know */
    if (p->places > PARTICLES || p->first >= p->places || p->last >= p->places || !p->weight || !p->weights ||
        p->weights > POINTS || p->airs > POINTS || (air && (!p->air || !p->airs || !birth))) return -1;
    return 1;
}

static void step(const parts* p, float size, v4 wind)
{
    const float now = real(p->group + 112), dt = now - real(p->move + 8);
    curve c;
    curve_read(&c, p->weight, p->weights);
    const v4 pull = (get4(p->move + 32) + (v4){0.0f, -curve_at(&c, now), 0.0f, 0.0f}) * dt;
    const float share = real(p->move + 48);
    const v4 drift = share != 0.0f ? wind * share : (v4){0};
    v4 low = (v4){0} + 2139095040.0f, high = (v4){0} - 8388608.0f;
    if (p->air) curve_read(&c, p->air, p->airs);
    for (uint32_t run = p->first > p->last ? 0u : 1u; run < 2u; run++) {
        const uint32_t from = run && p->first <= p->last ? p->first : run ? p->first : 0u;
        const uint32_t to = run && p->first > p->last ? p->places - 1u : p->last;
        for (uint32_t i = from; i <= to; i++) {
            v4 speed = get4(p->speed + 16 * i);
            const v4 place = get4(p->place + 16 * i) + (drift + speed) * dt;
            put4(p->place + 16 * i, place);
            low = lesser(low, place); high = greater(high, place);
            speed += pull;
            if (p->air) {
                const float age = now - real(p->birth + 4 * i), loss = curve_at(&c, age > 0.0f ? age : 0.0f) * dt;
                const v4 s = speed * speed;
                const float fast = sqrtf(s[0] + s[2] + (s[1] + s[3]));
                if (fast != 0.0f && !(loss > fast)) speed -= speed * (loss / fast);
                else speed = (v4){0};
            }
            put4(p->speed + 16 * i, speed);
        }
    }
    const float half = size * 0.5f;
    put4(p->group + 144, low - half);
    put4(p->group + 160, high + half);
    memcpy(p->move + 8, p->group + 112, 4);
}

int ds2_movement(uint8_t* mem, uint32_t list, uint32_t count, const uint8_t* wind)
{
    parts p;
    for (uint32_t i = 0; i < count; i++)
        if (open_entry(mem, mem + list + 32 * i, &p) < 0) return 0;
    const v4 w = get4(wind);
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* const e = mem + list + 32 * i;
        if (open_entry(mem, e, &p) > 0) step(&p, real(e + 16), w);
    }
    return 1;
}
