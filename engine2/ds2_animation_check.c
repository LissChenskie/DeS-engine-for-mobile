/* The native animation against the console's own program (its translation, linked in), on made-up jobs. PC only. */
#include "spu_context.h"
#include "ds2_animation.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#undef spu_wrch
#undef spu_rdch
#define MEM (16u << 20)
static uint8_t *s_old, *s_new;
typedef void (*fn)(spu_context*);
static fn s_fn[0x40000 / 4];
static uint32_t s_ch[32];
int g_spu_wrch_diag, g_spu_rdch_diag, g_spu_ls_watch_n;
volatile int g_spu_direct = 1;
uint8_t g_spu_stack_reset_hint[1024];
SPU_THREAD_LOCAL void (*g_spu_trampoline_fn)(spu_context*);
_Atomic(uint64_t) g_spu_mfc_cache_gen;
void spu_register_function(uint32_t a, void (*f)(spu_context*)) { s_fn[(a & 0x3FFFF) / 4] = f; }
void spu_indirect_branch(spu_context* c) { const fn f = s_fn[(c->pc & 0x3FFFF) / 4]; if (!f) { printf("no code at %x from %x\n", c->pc, c->gpr[0]._u32[0]); exit(1); } f(c); }
void spu_drain_call(spu_context* c, uint32_t back) { (void)back; void (*f)(spu_context*); while ((f = g_spu_trampoline_fn) != 0) { g_spu_trampoline_fn = 0; f(c); } }
void spu_wrch(spu_context* c, uint32_t ch, u128 v)
{
    if (ch < 32) s_ch[ch] = v._u32[0];
    if (ch == MFC_WrTagMask) c->mfc_tag_mask = v._u32[0];
    if (ch != MFC_Cmd) return;
    const uint32_t ls = s_ch[16] & 0x3FFFF, ea = s_ch[18], n = s_ch[19];
    if (ea + n > MEM || ls + n > 0x40000 || n > 16384) { printf("DMA %x at %x, %u bytes\n", s_ch[21], ea, n); exit(1); }
    if (s_ch[21] & 0x40) memcpy(c->ls + ls, s_old + ea, n); else memcpy(s_old + ea, c->ls + ls, n);
}
u128 spu_rdch(spu_context* c, uint32_t ch) { u128 v; memset(&v, 0, sizeof v); v._u32[0] = ch == MFC_RdAtomicStat ? 0 : c->mfc_tag_mask; return v; }
uint32_t spu_rchcnt(spu_context* c, uint32_t ch) { (void)c; (void)ch; return 1; }
void spu_getllar_poll_wait(spu_context* c) { (void)c; }
void spu_rdch_lr_wait(spu_context* c) { (void)c; }
void spu_img_restore(spu_context* c, int32_t i) { (void)c; (void)i; }
void spu_ls_watch_slow(uint32_t a, int w, const uint8_t* p, uint32_t pc, uint32_t lr) { (void)a; (void)w; (void)p; (void)pc; (void)lr; }
void spu_halt(spu_context* c) { printf("the old program halted at %x\n", c->pc); exit(1); }
void spu_stop(spu_context* c) { printf("the old program stopped at %x\n", c->pc); exit(1); }

static uint32_t s_top, s_seed = 7;
static uint32_t rnd(uint32_t n) { s_seed = s_seed * 1664525u + 1013904223u; return (s_seed >> 8) % n; }
static float rf(float a, float b) { return a + (b - a) * (float)rnd(100001) / 100000.0f; }
static uint32_t room(uint32_t n) { const uint32_t a = s_top; s_top += (n + 255u) & ~127u; return a; }
static void w(uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(s_old + a, &v, 4); }
static void h(uint32_t a, uint32_t v) { s_old[a] = (uint8_t)(v >> 8); s_old[a + 1] = (uint8_t)v; }
static void wf(uint32_t a, float f) { uint32_t v; memcpy(&v, &f, 4); w(a, v); }
static uint32_t g(const uint8_t* m, uint32_t a) { uint32_t v; memcpy(&v, m + a, 4); return __builtin_bswap32(v); }
static float gf(const uint8_t* m, uint32_t a) { const uint32_t v = g(m, a); float f; memcpy(&f, &v, 4); return f; }
static void bone(uint32_t a)
{
    float q[4], l = 0;
    for (int i = 0; i < 4; i++) { q[i] = rf(-1, 1); l += q[i] * q[i]; }
    for (int i = 0; i < 4; i++) { wf(a + 4 * i, i == 3 ? 0 : rf(-3, 3)); wf(a + 16 + 4 * i, q[i] / sqrtf(l)); wf(a + 32 + 4 * i, i == 3 ? 0 : rf(0.7f, 1.3f)); }
}
static uint32_t s_moving;
/* pieces of one animation at p; returns how many */
static uint32_t pieces(uint32_t p, unsigned kind, uint32_t frame, unsigned tracks, unsigned floats)
{
    const uint32_t head = room(96);
    w(head + 16, tracks); w(head + 20, floats);
    w(p, head); w(p + 4, 96);
    if (kind == 1) {
        const uint32_t a = room(96 * tracks), b = room(8 * floats + 16);
        for (uint32_t i = 0; i < 2 * tracks; i++) bone(a + 48 * i);
        for (uint32_t i = 0; i < 2 * floats; i++) wf(b + 4 * i, rf(-1, 1));
        w(p + 12, a); w(p + 16, 96 * tracks); w(p + 24, b); w(p + 28, (8 * floats + 15) & ~15u);
        return floats ? 3 : 2;
    }
    const unsigned size = kind == 3 ? 16u << rnd(3) : 8u + rnd(25), kept = getenv("KEPT") ? kind == 3 ? rnd(3) * 4 : rnd(3) : 0, all = frame + 4u + rnd(40);
    uint32_t moving = 0, still = 0;
    const uint32_t fixed = room(16384), masks = 0, values = (2 * (tracks + floats) + 15) & ~15u;
    for (unsigned i = 0; i < tracks; i++) {
        uint32_t m = rnd(1024);
        const uint32_t t = rnd(5) ? 0 : 2, q = rnd(5) ? 1 : 2, s = rnd(3) ? 2 : 0;
        if (t == 2) m &= ~7u; if (q == 2) m &= ~0x78u; if (s == 2) m &= ~0x380u;
        h(fixed + masks + 2 * i, m << 6 | s << 4 | q << 2 | t);
        const int c = __builtin_popcount(m);
        moving += c; still += (t != 2) * 3 + (q != 2) * 4 + (s != 2) * 3 - c;
    }
    for (unsigned i = 0; i < floats; i++) { const int c = rnd(2); h(fixed + 2 * (tracks + i), c ? 0 : 1); moving += c; still += !c; }
    for (uint32_t i = 0; i < still; i++) wf(fixed + values + 4 * i, rnd(12) ? rf(-0.6f, 0.6f) : rnd(2) ? 2.0f : -2.0f);
    const uint32_t o = values + ((4 * still + 15) & ~15u), sc = o + ((4 * moving + 15) & ~15u), b = sc + ((4 * moving + 15) & ~15u), end = b + ((moving + 15) & ~15u);
    uint32_t bytes = 0;
    for (uint32_t i = 0; i < moving; i++) { const uint32_t n = rnd(3) ? 2 + rnd(15) : rnd(2) ? 8 : 16; const float wide = rf(0.2f, 2); wf(fixed + o + 4 * i, -wide * rf(0, 1)); wf(fixed + sc + 4 * i, wide); s_old[fixed + b + i] = (uint8_t)n; bytes += 8 * kept + size * (n + 1) / 8 + 8; }
    w(head + 36, all); w(head + 40, size); s_old[head + 44] = 16; s_old[head + 45] = (uint8_t)kept; w(head + 48, moving);
    w(head + 52, o); w(head + 56, sc); w(head + 60, b);
    if (kind == 3) { w(head + 64, masks); w(head + 68, values); } else { w(head + 72, masks); w(head + 80, values); }
    w(p + 12, fixed); w(p + 16, end);
    s_moving += moving;
    const uint32_t blocks = frame % size + 1 == size ? 2 : 1;
    for (uint32_t k = 0; k < blocks; k++) {
        const uint32_t d = room(bytes + 64), skip = rnd(16);
        for (uint32_t i = 0; i < bytes + 32; i++) s_old[d + i] = (uint8_t)rnd(256);
        /* numbers kept whole must be numbers */
        w(p + 24 + 12 * k, d); w(p + 28 + 12 * k, (bytes + 47) & ~15u); s_old[p + 32 + 12 * k] = (uint8_t)skip;
        if (kept) { uint32_t at = 8 * skip; for (uint32_t i = 0; i < moving; i++) {
            const unsigned n = s_old[fixed + b + i], here = kind == 2 ? (frame / size + k) * size + size > all ? all - (frame / size + k) * size : size : size, v = here - kept, count = (v * n + 7) / 8 * 8 / n; const uint8_t* m = s_old + d + at / 8 + 4 * kept; unsigned c = 0;
            for (unsigned j = 0; j < kept; j++) { const float f = rf(-1, 1); memcpy(s_old + d + at / 8 + 4 * j, &f, 4); }
            for (unsigned j = 0; j < count; j++) c += !(m[j >> 3] >> (j & 7) & 1);
            at += kind == 3 ? (count + 32 * kept + c * n + 7) / 8 * 8 : 32 * kept + (v * n + 7) / 8 * 8; } }
    }
    return 2 + blocks;
}
int main(int argc, char** argv)
{
    extern void OLD_REGISTER(void); extern void OLD_COMBINE(spu_context*); extern void OLD_SAMPLE(spu_context*);
    setvbuf(stdout, 0, _IONBF, 0);
    const int rounds = argc > 2 ? atoi(argv[2]) : 200, only = argc > 3 ? atoi(argv[3]) : 0;
    s_old = calloc(1, MEM + 64); s_new = calloc(1, MEM + 64);
    spu_context* c = _aligned_malloc(sizeof *c, 128);
    static uint8_t image[1 << 20]; FILE* f = fopen(argv[1], "rb"); if (!f) return 1; fread(image, 1, sizeof image, f); fclose(f);
    OLD_REGISTER();
    unsigned bad[3] = { 0 }, seen[3] = { 0 }, shown = 0, skipped = 0; double far = 0, t_old = 0, t_new = 0;
    for (int round = 0; round < rounds; round++) {
        memset(s_old, 0, MEM); s_top = 0x10000;
        const int combine = rnd(4) != 0;
        const unsigned bones = 4 + rnd(26), slots = rnd(3) ? 0 : 1 + rnd(12), inputs = 1 + rnd(4), kind1 = only ? only : 0;
        const uint32_t job = room(128), in = room(192 * inputs), out = room(48 * bones), fout = room(4 * slots + 16);
        uint32_t outs[4] = { out }, fouts[4] = { fout }, sizes[4] = { bones }, fsizes[4] = { slots };
        if (combine) {
            w(job + 4, 57344); wf(job + 0x0C, 0.1f); w(job + 0x14, bones); w(job + 0x18, slots); w(job + 0x1C, in); w(job + 0x20, inputs);
            w(job + 0x24, bones); w(job + 0x28, slots); w(job + 0x2C, out); w(job + 0x30, fout);
            const uint32_t ref = room(48 * bones), par = room(2 * bones);
            for (uint32_t i = 0; i < bones; i++) { bone(ref + 48 * i); h(par + 2 * i, i ? rnd(i) : 0xFFFF); }
            w(job + 8, ref); if (rnd(2)) w(job + 0x10, par);
        } else { w(job + 4, 57344); w(job + 8, in); w(job + 12, inputs); }
        for (unsigned k = 0; k < inputs; k++) {
            const unsigned kind = kind1 ? kind1 : rnd(5) ? 3 : rnd(2) ? 2 : 1, tracks = combine ? 1 + rnd(bones) : 1 + rnd(26);
            const uint32_t i = in + (combine ? 192 : 160) * k, frame = rnd(90);
            w(i, frame); wf(i + 4, rf(0, 1));
            if (combine) {
                const uint32_t map = room(2 * tracks), tw = room(tracks), fm = room(2 * slots + 2);
                wf(i + 8, rnd(9) ? rf(0.1f, 1) : 0.0f);
                for (uint32_t j = 0; j < tracks; j++) { h(map + 2 * j, rnd(12) ? j : 0xFFFF); s_old[tw + j] = (uint8_t)(rnd(4) ? 255 : rnd(256)); }
                for (uint32_t j = 0; j < slots; j++) h(fm + 2 * j, j);
                w(i + 0x10, map); w(i + 0x14, tracks); w(i + 0x18, fm); w(i + 0x1C, slots);
                s_old[i + 0x20] = k && rnd(3) == 0; w(i + 0x24, kind); w(i + 0xA0, pieces(i + 0x28, kind, frame, tracks, slots));
                if (rnd(2)) { w(i + 0xA4, tw); w(i + 0xA8, tracks); }
            } else {
                w(i + 8, tracks); w(i + 12, slots); w(i + 16, kind); w(i + 0x8C, pieces(i + 0x14, kind, frame, tracks, slots));
                outs[k] = room(48 * tracks); fouts[k] = room(4 * slots + 16); sizes[k] = tracks; fsizes[k] = slots; w(i + 0x90, outs[k]); w(i + 0x94, fouts[k]);
            }
        }
        if (s_top > MEM) { printf("too much\n"); return 1; }
        memcpy(s_new, s_old, MEM);
        memset(c, 0, sizeof *c); c->ls = c->ls_store;
        const uint32_t ph = __builtin_bswap32(*(uint32_t*)(image + 0x1C)), pn = image[0x2D];
        for (uint32_t i = 0; i < pn; i++) { uint32_t e[8]; memcpy(e, image + ph + 32 * i, 32); for (int j = 0; j < 8; j++) e[j] = __builtin_bswap32(e[j]); if (e[0] == 1) memcpy(c->ls + e[2], image + e[1], e[4]); }
        { uint32_t v = __builtin_bswap32(0x10200u); for (int i = 0; i < 4; i++) memcpy(c->ls + 0xDDA0 + 4 * i, &v, 4); v = __builtin_bswap32(0x10180u); for (int i = 0; i < 4; i++) memcpy(c->ls + 0xDDD0 + 4 * i, &v, 4); }
        memcpy(c->ls + 0x10100, s_old + job, 64);
        c->gpr[1]._u32[0] = 0x3FFD0; c->gpr[3]._u32[0] = 0x10100; c->host_depth = 1; c->steps = 1;
        const clock_t t0 = clock();
        if (combine) OLD_COMBINE(c); else OLD_SAMPLE(c);
        spu_drain_call(c, 0);
        const clock_t t1 = clock();
        int ok = 0; for (int i = 0; i < 20; i++) ok = combine ? ds2_animation_combine(s_new, s_new + job) : ds2_animation_sample(s_new, s_new + job);
        t_old += (double)(t1 - t0); t_new += (double)(clock() - t1) / 20;
        if (!ok) { skipped++; continue; }
        for (unsigned k = 0; k < (combine ? 1u : inputs); k++) {
            for (uint32_t i = 0; i < sizes[k] * 12; i++) {
                if ((i & 3) == 3 && i % 12 / 4 != 1) continue;
                const float a = gf(s_old, outs[k] + 4 * i), b = gf(s_new, outs[k] + 4 * i); const double e = fabs((double)a - b);
                seen[combine]++;
                if (!(e < 0.003 * (1 + fabs(a)))) { bad[combine]++;
                    if (combine && getenv("WHY") && i % 12 == 4) { const uint32_t b = i / 12; printf("bone %u, least %.3f\n", b, gf(s_old, job + 12)); for (unsigned q = 0; q < inputs; q++) { const uint32_t e = in + 192 * q; const uint32_t mp = g(s_old, e + 0x10), tw = g(s_old, e + 0xA4); printf("  input %u: weight %.4f tracks %u top %u map %d byte %d\n", q, gf(s_old, e + 8), g(s_old, e + 0x14), s_old[e + 0x20], b < g(s_old, e + 0x14) ? (int16_t)(s_old[mp + 2 * b] << 8 | s_old[mp + 2 * b + 1]) : -9, tw ? s_old[tw + b] : -1); } printf("  ref %.3f %.3f %.3f %.3f\n", gf(s_old, g(s_old, job + 8) + 48 * b + 16), gf(s_old, g(s_old, job + 8) + 48 * b + 20), gf(s_old, g(s_old, job + 8) + 48 * b + 24), gf(s_old, g(s_old, job + 8) + 48 * b + 28)); }
                    if (shown++ < 12) printf("round %d %s input %u of %u, kind %u, %u pieces, bone %u part %u: old %.5f new %.5f\n", round, combine ? "combine" : "sample", k, inputs, g(s_old, in + (combine ? 0x24 : 0x10)), g(s_old, in + (combine ? 0xA0 : 0x8C)), i / 12, i % 12, a, b); }
                else if (e > far) far = e;
            }
            for (uint32_t i = 0; i < fsizes[k]; i++) { const float a = gf(s_old, fouts[k] + 4 * i), b = gf(s_new, fouts[k] + 4 * i); seen[2]++; if (!(fabs(a - b) < 0.003 * (1 + fabs(a)))) { bad[2]++; if (shown++ < 12) printf("round %d combine %d float %u of %u: old %.5f new %.5f\n", round, combine, i, fsizes[k], a, b); } }
        }
    }
    printf("%d jobs, %u left to the old program; wrong: %u of %u in samples, %u of %u in combined poses, %u of %u floats; largest difference %.5f; time old %.0f, new %.0f us a job\n", rounds, skipped, bad[0], seen[0], bad[1], seen[1], bad[2], seen[2], far, t_old * 1e6 / CLOCKS_PER_SEC / rounds, t_new * 1e6 / CLOCKS_PER_SEC / rounds);
    return 0;
}
