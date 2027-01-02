/* See ds2_sound.h.
 *
 * A group (all numbers big-endian): +2048 and +2560 four volumes a voice for the two mixes, +3072 and +4096 the mixes (four
 * floats a sample), +5136 the voices, 208 bytes each, +11792 their envelopes, 40 each, +13072 their speeds (samples of the
 * sound per sample of the output), +13200 and +13220 the group's two faders, +13248 each voice's samples after the envelope,
 * +21440 and +21696 the faders' samples.
 *
 * A voice: +0 the packed block it plays, +16 its 28 samples, +128 the last two, +144 the next sample to take, +148 where the
 * next block is, +152 the start of the sound, +156 flags, +160 where the loop starts, +164 the same given by the game
 * (-1 = none), +168 the place between two samples, +172 -1000 = just started, +176 the four samples around the place,
 * +192 the start for the next key, +196 the noise's bits, +198 noise instead of a sound, +199 it plays. */
#include "ds2_sound.h"
#include <pthread.h>
#include <string.h>
#ifdef __aarch64__
#include <arm_neon.h>
#endif

typedef float v4 __attribute__((vector_size(16)));
typedef uint8_t b16 __attribute__((vector_size(16)));

enum { MOST = 64, BLOCK = 28, SOUNDS_AT = 0x1FD80, FILTER_AT = 0x97A0 };

static inline uint32_t word(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline float real(const uint8_t* p) { const uint32_t v = word(p); float f; memcpy(&f, &v, 4); return f; }
static inline int half(const uint8_t* p) { return (int16_t)(p[0] << 8 | p[1]); }
static inline void put(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline void put_real(uint8_t* p, float f) { uint32_t v; memcpy(&v, &f, 4); put(p, v); }
static inline void put_half(uint8_t* p, int v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline v4 turn(v4 v) { return (v4)__builtin_shufflevector((b16)v, (b16)v, 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12); }
static inline v4 get4(const uint8_t* p) { v4 v; memcpy(&v, p, 16); return turn(v); }
static inline void put4(uint8_t* p, v4 v) { v = turn(v); memcpy(p, &v, 16); }

static inline void reals(float* restrict to, const uint8_t* restrict from, unsigned n)
{
    while (n >= 4) { const v4 v = get4(from); memcpy(to, &v, 16); to += 4; from += 16; n -= 4; }
    for (unsigned i = 0; i < n; i++) to[i] = real(from + 4 * i);
}
static inline void put_reals(uint8_t* restrict to, const float* restrict from, unsigned n)
{
    while (n >= 4) { v4 v; memcpy(&v, from, 16); put4(to, v); to += 16; from += 4; n -= 4; }
    for (unsigned i = 0; i < n; i++) put_real(to + 4 * i, from[i]);
}

/* The filter between samples: 256 places, four weights each. The program keeps them as 512 floats. */
static float s_filter[256][4] __attribute__((aligned(16)));
static const uint8_t* s_program;
static void filter_open(void)
{
    const uint8_t* const t = s_program + FILTER_AT;
    for (unsigned i = 0; i < 256; i++) {
        s_filter[i][0] = real(t + 4 * i); s_filter[i][1] = real(t + 4 * (256 + i));
        s_filter[i][2] = real(t + 4 * (511 - i)); s_filter[i][3] = real(t + 4 * (255 - i));
    }
}

/* The next 28 samples of the sound; 0 = it is over (then they are silence). */
static int next_block(const uint8_t* mem, const uint8_t* store, uint8_t* v)
{
    static const float first[16] = { 0.0f, 0.9375f, 1.796875f, 1.53125f, 1.90625f }, second[16] = { 0.0f, 0.0f, -0.8125f, -0.859375f, -0.9375f };
    int flags = half(v + 156);
    if (flags & 256) { flags |= 1; put_half(v + 156, flags); }
    if (flags & 512) {
        put_half(v + 156, flags | 2);
        memset(v + 16, 0, 4 * BLOCK);
        put(v + 144, 0);
        return 0;
    }
    const uint32_t at = word(v + 148);
    memcpy(v, mem + (uint32_t)(word(store + SOUNDS_AT) + word(v + 152) + at), 16);
    const unsigned mark = v[1];
    if (mark & 4) put(v + 160, at);
    if (!(mark & 1)) put(v + 148, at + 16);
    else if (mark & 2) { put_half(v + 156, flags | 256); put(v + 148, (int32_t)word(v + 164) >= 0 ? word(v + 164) : word(v + 160)); }
    else put_half(v + 156, flags | 256 | 512);
    const unsigned shift = v[0] & 15u, kind = v[0] >> 4;
    const float scale = shift < 13u ? 1.0f / (float)(8u << shift) : 0.0f, a = first[kind], b = second[kind];
    float s1 = real(v + 128), s2 = real(v + 132);
    float in[BLOCK], out[BLOCK];
    for (unsigned i = 0; i < BLOCK / 2; i++) {
        const uint8_t two = v[2 + i];
        in[2 * i] = (float)((int8_t)(two << 4) >> 4) * scale;
        in[2 * i + 1] = (float)((int8_t)two >> 4) * scale;
    }
    for (unsigned i = 0; i < BLOCK; i++) {
        const float s = b * s2 + (a * s1 + in[i]);
        s2 = s1; s1 = s;
        out[i] = s;
    }
    put_reals(v + 16, out, BLOCK);
    put_real(v + 128, s1); put_real(v + 132, s2);
    put(v + 144, 0);
    return 1;
}

/* The voice's samples at the output's rate; 0 = silence. */
static int play(const uint8_t* mem, const uint8_t* store, uint8_t* v, float speed, float* out, unsigned n)
{
    if (!v[199]) return 0;
    if (v[198]) {
        int bits = half(v + 196);
        float place = real(v + 168);
        for (unsigned i = 0; i < n; i++) {
            const int in = ((bits >> 10) ^ (bits >> 11) ^ (bits >> 12) ^ (bits >> 15) ^ 1) & 1;
            bits = (int16_t)(bits * 2 | in);
            out[i] = (float)bits;
            place += speed;
        }
        put_half(v + 196, bits); put_real(v + 168, place);
        return 1;
    }
    /* the four samples around the place, then those of the block that are still to come */
    float line[4 + BLOCK];
    unsigned at = 0, end;
    uint32_t next = word(v + 144);
    if (next > BLOCK) next = BLOCK;
    reals(line, v + 176, 4);
    int whole = (int32_t)word(v + 172);
    if (whole < 0) {
        for (unsigned i = 0; i < 4;) {
            if (next >= BLOCK) { if (!next_block(mem, store, v)) { next = 0; break; } next = 0; continue; }
            line[i++] = real(v + 16 + 4 * next++);
        }
        whole = 0;
    }
    reals(line + 4, v + 16 + 4 * next, BLOCK - next);
    end = 4 + BLOCK - next;
    float place = real(v + 168);
    for (unsigned i = 0; i < n; i++) {
#ifdef __aarch64__
        /* four at a time while the line holds what they need: the same steps in the same order */
        while (speed >= 0.0f && speed <= 3.5f && i + 4 <= n) {
            const float p1 = place + speed, p2 = p1 + speed, p3 = p2 + speed;
            const int f0 = (int)(place * 256.0f), f1 = (int)(p1 * 256.0f), f2 = (int)(p2 * 256.0f), f3 = (int)(p3 * 256.0f);
            const int d = (f0 >> 8) - whole, last = (f3 >> 8) - whole;
            if (d < 0 || d > 4 || last < d || (int)at + last > (int)end - 4) break;
            const float* const l = line + at - whole;
            const float32x4_t m0 = vmulq_f32(vld1q_f32(l + (f0 >> 8)), vld1q_f32(s_filter[f0 & 255]));
            const float32x4_t m1 = vmulq_f32(vld1q_f32(l + (f1 >> 8)), vld1q_f32(s_filter[f1 & 255]));
            const float32x4_t m2 = vmulq_f32(vld1q_f32(l + (f2 >> 8)), vld1q_f32(s_filter[f2 & 255]));
            const float32x4_t m3 = vmulq_f32(vld1q_f32(l + (f3 >> 8)), vld1q_f32(s_filter[f3 & 255]));
            vst1q_f32(out + i, vpaddq_f32(vpaddq_f32(m0, m1), vpaddq_f32(m2, m3)));
            at += (unsigned)last; whole = f3 >> 8; place = p3 + speed; i += 4;
        }
        if (i >= n) break;
#endif
        const int fine = (int)(place * 256.0f), now = fine >> 8;
        int go = now - whole;
        if (go > 4) go = 4;                                 /* as the old program: it never skips samples */
        while (go > 0) {
            if (at + 4 < end) { at++; go--; continue; }
            float h[4];
            memcpy(h, line + at, 16);
            const int more = next_block(mem, store, v);
            if (more) memcpy(line, h, 16);
            else { line[0] = h[1]; line[1] = h[2]; line[2] = h[3]; line[3] = 0.0f; go--; }
            reals(line + 4, v + 16, BLOCK);
            at = 0; end = 4 + BLOCK;
        }
        v4 s, w;
        memcpy(&s, line + at, 16); memcpy(&w, s_filter[fine & 255], 16);
        s *= w;
        out[i] = s[0] + s[1] + (s[2] + s[3]);
        whole = now;
        place += speed;
    }
    put(v + 144, BLOCK - (end - (at + 4)));
    put_real(v + 168, place - (float)whole);
    put(v + 172, 0);
    put_reals(v + 176, line + at, 4);
    return 1;
}

static inline float bent(float level, float rate) { level += level < 0.75f ? rate : rate * 0.25f; return level > 1.0f ? 1.0f : level; }

/* A stretch of the envelope: 1 = straight, 2 = bent when it rises and by a factor when it falls. */
static float stretch(float level, float rate, int kind, float* s, unsigned n)
{
    if (kind == 1 && rate < 0.0f) for (unsigned i = 0; i < n; i++) { level += rate; if (level < 0.0f) level = 0.0f; s[i] *= level; }
    else if (kind == 1) for (unsigned i = 0; i < n; i++) { level += rate; if (level > 1.0f) level = 1.0f; s[i] *= level; }
    else if (rate > 0.0f) for (unsigned i = 0; i < n; i++) { level = bent(level, rate); s[i] *= level; }
    else for (unsigned i = 0; i < n; i++) { level *= -rate; s[i] *= level; }
    return level;
}

/* +0 how it rises, +4 how fast, +8 the factor of the fall, +12 and +16 the hold, +20 where the fall ends, +24 and +28 the
 * release, +32 the state (0 silent, 1 cut off, 2 key on, 3 rises, 4 falls, 5 holds, 6 released), +36 the level. */
static void envelope(uint8_t* e, float* s, unsigned n)
{
    uint32_t state = word(e + 32);
    float level = real(e + 36);
    if (!state) { memset(s, 0, 4 * n); return; }
    if (state == 1) {
        for (unsigned i = 0; i < n; i++) { level = (float)((double)level * 0.89); s[i] *= level; }
        put_real(e + 36, level); put(e + 32, 2);
        return;
    }
    if (state == 2 && n) { *s++ = 0.0f; n--; level = 0.0f; state = 3; }
    if (state == 3) {
        const float rate = real(e + 4);
        const int kind = half(e);
        while (n) {
            level += kind == 2 && !(level < 0.75f) ? rate * 0.25f : rate;
            n--;
            if (!(level < 1.0f)) { level = 1.0f; state = 4; s++; break; }
            *s++ *= level;
        }
    }
    if (state == 4) {
        const float factor = real(e + 8), low = real(e + 20);
        while (n) {
            level *= factor;
            *s++ *= level; n--;
            if (!(level > low)) { state = 5; break; }
        }
    }
    if (state == 5) {
        const int kind = half(e + 12);
        const float rate = real(e + 16);
        if (kind && kind >= -2 && kind <= 2) level = stretch(level, kind < 0 ? -rate : rate, kind < 0 ? -kind : kind, s, n);
    } else if (state == 6) {
        const int kind = half(e + 24);
        if (kind && kind >= -2 && kind <= 2) {
            level = stretch(level, -real(e + 28), kind < 0 ? -kind : kind, s, n);
            if (level < 0x1p-15f) { level = 0.0f; state = 0; }
        }
    }
    put_real(e + 36, level); put(e + 32, state);
}

/* +0 the level, +4 the sign, +8 5 = it moves, +12 how, +16 how fast */
static void fader(uint8_t* f, uint8_t* out, unsigned n)
{
    float level = real(f), s[MOST];
    const float rate = real(f + 16), sign = f[4] ? -1.0f : 1.0f;
    const int kind = word(f + 8) == 5 ? half(f + 12) : 0;
    int over = 0;
    if (kind == -2) { for (unsigned i = 0; i < n; i++) { level *= rate; s[i] = sign * level; } if (level < 0x1p-15f) { level = 0.0f; over = 1; } }
    else if (kind == -1) { for (unsigned i = 0; i < n; i++) { level -= rate; if (level < 0x1p-15f) level = 0.0f; s[i] = sign * level; } over = level == 0.0f; }
    else if (kind == 1) { for (unsigned i = 0; i < n; i++) { level += rate; if (level > 1.0f) level = 1.0f; s[i] = sign * level; } over = !(level < 1.0f); }
    else if (kind == 2) { for (unsigned i = 0; i < n; i++) { level = bent(level, rate); s[i] = sign * level; } over = !(level < 1.0f); }
    else for (unsigned i = 0; i < n; i++) s[i] = sign * level;
    if (kind) put_real(f, level);
    if (over) put(f + 8, 0);
    put_reals(out, s, n);
}

/* A voice added to a mix, whose four channels lie one after another. A channel it is not heard in stays as it is: 0 times a
 * finite sample adds nothing. */
static inline void add(float mix[4][MOST], const uint8_t* volumes, const float* restrict s, unsigned n)
{
    for (unsigned c = 0; c < 4; c++) {
        const float by = real(volumes + 4 * c);
        float* restrict const m = mix[c];
        if (by != 0.0f) for (unsigned k = 0; k < n; k++) m[k] += by * s[k];
    }
}
static inline void put_mix(uint8_t* to, float mix[4][MOST], unsigned n)
{
    for (unsigned k = 0; k < n; k++) { const v4 v = { mix[0][k], mix[1][k], mix[2][k], mix[3][k] }; put4(to + 16 * k, v); }
}

int ds2_sound_group(const uint8_t* mem, uint8_t* store, uint32_t group, uint32_t count)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (!count || count > MOST || (group & 15u) || group > 0x40000u - 21952u) return 0;
    s_program = store;
    pthread_once(&once, filter_open);
    uint8_t* const g = store + group;
    fader(g + 13200, g + 21440, count);
    fader(g + 13220, g + 21696, count);
    float near[4][MOST] __attribute__((aligned(16))), far[4][MOST] __attribute__((aligned(16)));
    memset(near, 0, sizeof near); memset(far, 0, sizeof far);
    for (unsigned i = 0; i < 32; i++) {
        uint8_t *const v = g + 5136 + 208 * i, *const e = g + 11792 + 40 * i, *const o = g + 13248 + 256 * i;
        if (word(e + 32) == 2) {                            /* key on */
            memset(v + 128, 0, 12);
            put(v + 144, BLOCK); put(v + 148, 0); memcpy(v + 152, v + 192, 4); put_half(v + 156, 0);
            put(v + 164, 0xFFFFFFFFu); put(v + 168, 0); put(v + 172, (uint32_t)-1000);
            v[199] = 1;
        }
        float s[MOST];
        const int sounds = play(mem, store, v, real(g + 13072 + 4 * i), s, count);
        if (!sounds) memset(s, 0, 4 * count);
        envelope(e, s, count);
        if (!word(e + 32)) v[199] = 0;
        put_reals(o, s, count);
        if (!sounds) continue;
        add(near, g + 2048 + 16 * i, s, count);
        add(far, g + 2560 + 16 * i, s, count);
    }
    put_mix(g + 3072, near, count); put_mix(g + 4096, far, count);
    return 1;
}
