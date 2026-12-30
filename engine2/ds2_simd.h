/* Four numbers at once, for the engine's own jobs. Clang's vectors: NEON on the phone, SSE on the PC the checks run on. */
#ifndef DS2_SIMD_H
#define DS2_SIMD_H
#include <math.h>
#include <stdint.h>
#include <string.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
typedef float    f4 __attribute__((ext_vector_type(4)));
typedef int32_t  i4 __attribute__((ext_vector_type(4)));
typedef uint32_t u4 __attribute__((ext_vector_type(4)));
typedef uint8_t  b16 __attribute__((ext_vector_type(16)));
typedef struct { f4 x, y, z; } f4x3;                     /* four vectors, component by component */

static inline f4 f4_all(float a) { return (f4){ a, a, a, a }; }
static inline u4 u4_all(uint32_t a) { return (u4){ a, a, a, a }; }
static inline f4 as_f4(u4 a) { f4 r; memcpy(&r, &a, 16); return r; }
static inline u4 as_u4(f4 a) { u4 r; memcpy(&r, &a, 16); return r; }
static inline f4 f4_pick(i4 m, f4 a, f4 b) { return as_f4(((u4)m & as_u4(a)) | (~(u4)m & as_u4(b))); }   /* m ? a : b */
static inline u4 u4_swap(u4 a) { b16 b; memcpy(&b, &a, 16); b = __builtin_shufflevector(b, b, 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12); memcpy(&a, &b, 16); return a; }
static inline int i4_any(i4 m)
{
#if defined(__aarch64__)
    return vmaxvq_u32((uint32x4_t)m) != 0u;
#else
    return (m.x | m.y | m.z | m.w) != 0;
#endif
}
static inline f4 f4_sqrt(f4 a)
{
#if defined(__aarch64__)
    return (f4)vsqrtq_f32((float32x4_t)a);
#else
    return (f4){ sqrtf(a.x), sqrtf(a.y), sqrtf(a.z), sqrtf(a.w) };
#endif
}
/* to integers as the SPU does: towards 0, kept in range */
static inline int32_t to_i(float x) { return x >= 2147483648.0f ? INT32_MAX : x <= -2147483648.0f ? INT32_MIN : x != x ? 0 : (int32_t)x; }
static inline uint32_t to_u(float x) { return x >= 4294967296.0f ? UINT32_MAX : x > 0.0f ? (uint32_t)x : 0u; }
static inline u4 f4_to_u(f4 a)
{
#if defined(__aarch64__)
    return (u4)vcvtq_u32_f32((float32x4_t)a);
#else
    return (u4){ to_u(a.x), to_u(a.y), to_u(a.z), to_u(a.w) };
#endif
}
/* rows <-> columns */
static inline void f4_turn(f4* a, f4* b, f4* c, f4* d)
{
    const f4 p = __builtin_shufflevector(*a, *b, 0, 4, 1, 5), q = __builtin_shufflevector(*a, *b, 2, 6, 3, 7);
    const f4 r = __builtin_shufflevector(*c, *d, 0, 4, 1, 5), s = __builtin_shufflevector(*c, *d, 2, 6, 3, 7);
    *a = __builtin_shufflevector(p, r, 0, 1, 4, 5); *b = __builtin_shufflevector(p, r, 2, 3, 6, 7);
    *c = __builtin_shufflevector(q, s, 0, 1, 4, 5); *d = __builtin_shufflevector(q, s, 2, 3, 6, 7);
}
static inline uint32_t be32(const void* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline float bef(const void* p) { const uint32_t v = be32(p); float f; memcpy(&f, &v, 4); return f; }
static inline f4 bef4(const void* p) { u4 v; memcpy(&v, p, 16); return as_f4(u4_swap(v)); }
/* four big-endian floats that lie at base + 4*i[k] */
static inline f4 bef_at(const uint8_t* base, const uint32_t i[4])
{
    u4 v; memcpy(&v, base + 4u * i[0], 4);
    uint32_t t; memcpy(&t, base + 4u * i[1], 4); v.y = t; memcpy(&t, base + 4u * i[2], 4); v.z = t; memcpy(&t, base + 4u * i[3], 4); v.w = t;
    return as_f4(u4_swap(v));
}
static inline f4 f4_dot(f4x3 a, f4x3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline f4x3 f4x3_add(f4x3 a, f4x3 b) { return (f4x3){ a.x + b.x, a.y + b.y, a.z + b.z }; }
static inline f4x3 f4x3_sub(f4x3 a, f4x3 b) { return (f4x3){ a.x - b.x, a.y - b.y, a.z - b.z }; }
static inline f4x3 f4x3_by(f4x3 a, f4 k) { return (f4x3){ a.x * k, a.y * k, a.z * k }; }
static inline f4x3 f4x3_unit(f4x3 a)
{
    const f4 l = f4_dot(a, a);
    const i4 good = (l > f4_all(0.0f)) & (l < f4_all(INFINITY));
    return f4x3_by(a, f4_pick(good, f4_all(1.0f) / f4_sqrt(f4_pick(good, l, f4_all(1.0f))), f4_all(1.0f)));
}
static inline f4 f4_sat(f4 a) { a = f4_pick(a > f4_all(0.0f), a, f4_all(0.0f)); return f4_pick(a < f4_all(1.0f), a, f4_all(1.0f)); }
#endif
