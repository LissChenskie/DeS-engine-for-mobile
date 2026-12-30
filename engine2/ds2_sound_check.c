/* The native voices against the console's own program (its translation, linked in), on made-up sounds. PC only. */
#include "spu_context.h"
#include "ds2_sound.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#undef spu_wrch
#undef spu_rdch
#define MEM (1u << 20)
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

int ds2_sound_job(uint8_t* a, uint32_t b, uint32_t c) { (void)a; (void)b; (void)c; return 0; }   /* the old program stays the old one */
void OLD_REGISTER(void); void OLD_GROUP(spu_context*);

static uint32_t s_seed = 7;
static uint32_t rnd(uint32_t n) { s_seed = s_seed * 1664525u + 1013904223u; return (s_seed >> 8) % n; }
static float rf(float a, float b) { return a + (b - a) * (float)rnd(100001) / 100000.0f; }
static void w(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static void h(uint8_t* p, int v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void wf(uint8_t* p, float f) { uint32_t v; memcpy(&v, &f, 4); w(p, v); }
static float gf(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); v = __builtin_bswap32(v); float f; memcpy(&f, &v, 4); return f; }

int main(int argc, char** argv)
{
    static spu_context c;
    static uint8_t mem[MEM], store[0x40000], image[1 << 20];
    enum { G = 0x10000, N = 64 };
    const int rounds = argc > 2 ? atoi(argv[2]) : 300;
    s_old = mem; c.ls = c.ls_store;
    FILE* f = fopen(argv[1], "rb"); if (!f) return 1;
    fread(image, 1, sizeof image, f); fclose(f);
#define B4(p) ((uint32_t)(p)[0] << 24 | (p)[1] << 16 | (p)[2] << 8 | (p)[3])
    const uint8_t* const ph = image + B4(image + 28);
    for (int i = 0; i < (image[44] << 8 | image[45]); i++) if (B4(ph + 32 * i) == 1) memcpy(store + B4(ph + 32 * i + 8), image + B4(ph + 32 * i + 4), B4(ph + 32 * i + 16));
    OLD_REGISTER();
    for (uint32_t i = 0; i < MEM; i += 16) {                /* 16 sounds of 64 KB, the last block of each says what then */
        for (int k = 2; k < 16; k++) mem[i + k] = (uint8_t)rnd(256);
        mem[i] = (uint8_t)(rnd(5) << 4 | (4 + rnd(6)));
        mem[i + 1] = i % 0x10000 == 64 ? 4 : i % 0x10000 == 0x400 ? (i >> 16 & 1 ? 3 : 1) : 0;
    }
    uint8_t* const g = store + G;
    w(store + 0x1FD80, 0);
    for (int v = 0; v < 32; v++) {
        uint8_t *const e = g + 11792 + 40 * v, *const o = g + 5136 + 208 * v;
        w(o + 192, rnd(16) << 16); w(o + 196, 0x12340000u | (v == 5) << 8); w(o + 164, ~0u);
        w(e + 32, v < 28 ? 2 : 0); h(e, rnd(3)); wf(e + 4, rf(0.001f, 0.02f)); wf(e + 8, rf(0.99f, 0.9999f)); h(e + 12, rnd(5) - 2); wf(e + 16, rf(-0.002f, 0.002f)); wf(e + 20, rf(0.2f, 0.9f));
        h(e + 24, rnd(5) - 2); wf(e + 28, rf(0.0005f, 0.01f));
        wf(g + 13072 + 4 * v, v & 1 ? rf(0.2f, 1.0f) : rf(0.5f, 3.9f));
        for (int k = 0; k < 4; k++) { wf(g + 2048 + 16 * v + 4 * k, rf(-1, 1)); wf(g + 2560 + 16 * v + 4 * k, rf(-1, 1)); }
    }
    memcpy(c.ls, store, sizeof store);
    double worst = 0, loud = 0, told = 0; long wrong = 0, all = 0;
    clock_t to = 0, tn = 0;
    for (int r = 0; r < rounds; r++) {
        for (int m = 0; m < 2; m++) {                       /* the same orders to both */
            uint8_t* const q = (m ? c.ls : store) + G; const uint32_t keep = s_seed;
            for (int k = 0; k < 2; k++) if (rnd(9) == 0) { uint8_t* const t = q + 13200 + 20 * k; wf(t, rf(0.1f, 1)); t[4] = (uint8_t)rnd(2); w(t + 8, 5); const int kind = rnd(5) - 2; h(t + 12, kind); wf(t + 16, kind == -2 ? 0.99f : 0.004f); }
            const int v = rnd(32), what = rnd(12);
            if (what < 3) w(q + 11792 + 40 * v + 32, what == 0 ? 6 : what == 1 ? 1 : 2);
            if (!m) s_seed = keep;
        }
        clock_t t = clock(); if (!ds2_sound_group(mem, store, G, N)) { printf("not taken\n"); return 1; } tn += clock() - t;
        memset(c.gpr, 0, sizeof c.gpr); c.host_depth = 1; c.steps = 1;
        c.gpr[1]._u32[0] = 0x3FF00; for (int k = 0; k < 4; k++) { c.gpr[3]._u32[k] = G; c.gpr[4]._u32[k] = N; }
        t = clock(); OLD_GROUP(&c); spu_drain_call(&c, 0); to += clock() - t;
        static const struct { const char* name; uint32_t at, n; float slack; } part[] = {
            { "mix 1", 3072, N * 4, 0.03f }, { "mix 2", 4096, N * 4, 0.03f }, { "voices", 13248, 64 * 32, 0.01f }, { "faders", 21440, 128, 0.0001f }, { "envelopes", 11792, 320, 0.0001f } };
        for (int p = 0; p < 5; p++) for (uint32_t i = 0; i < part[p].n; i++) {
            const float a = gf(c.ls + G + part[p].at + 4 * i), b = gf(store + G + part[p].at + 4 * i), d = fabsf(a - b);
            if (p == 4 && i % 10 != 9 && i % 10 != 8) continue;
            if (p == 4 && i % 10 == 8) { if (memcmp(c.ls + G + 11792 + 4 * i, store + G + 11792 + 4 * i, 4)) { wrong++; if (told++ < 12) printf("round %d voice %u state differs\n", r, i / 10); } continue; }
            all++; if (fabsf(a) > loud) loud = fabsf(a);
            if (d <= part[p].slack + fabsf(a) * 0.001f) { if (d > worst) worst = d; continue; }
            wrong++; if (told++ < 12) printf("round %d %s %u: old %g new %g\n", r, part[p].name, i, a, b);
        }
    }
    printf("%d rounds, %ld values, %ld wrong, largest value %g, largest difference let pass %g; old %.1f, new %.1f us a group\n", rounds, all, wrong, loud, worst, to * 1e6 / CLOCKS_PER_SEC / rounds, tn * 1e6 / CLOCKS_PER_SEC / rounds);
    return wrong != 0;
}
