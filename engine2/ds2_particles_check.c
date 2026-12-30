/* The native particles against the console's own two programs (their translation, linked in), on made-up clusters. PC only. */
#include "spu_context.h"
#include "ds2_particles.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MEM (32u << 20)
#define MOST 37u
static uint8_t *s_old, *s_new, *s_mem;
/* ---- as much of a SPU as the programs use ---- */
typedef void (*fn)(spu_context*);
static fn s_fn[0x40000 / 4];
void spu_register_function(uint32_t a, void (*f)(spu_context*)) { s_fn[(a & 0x3FFFF) / 4] = f; }
void spu_indirect_branch(spu_context* c) 
{
    const fn f = s_fn[(c->pc & 0x3FFFF) / 4];
    if (!f) { printf("no code at %x, called from %x, stack %x\n", c->pc, c->gpr[0]._u32[0], c->gpr[1]._u32[0]); exit(1); }
    f(c);
}
void spu_drain_call(spu_context* c, uint32_t back) { (void)back; void (*f)(spu_context*); while ((f = g_spu_trampoline_fn) != 0) { g_spu_trampoline_fn = 0; f(c); } }
static volatile int s_round;
static uint32_t s_ch[32];
static unsigned s_messages, s_done;      /* what the old program put into the queue it reports to */
static void dma(spu_context* c)
{
    const uint32_t ls = s_ch[16] & 0x3FFFF, ea = s_ch[18], n = s_ch[19], cmd = s_ch[21];
    c->atomic_stat = 0;
    static int shown; if (getenv("DMA") && shown++ < 40) printf("  dma %02x ls %05x ea %06x n %u, at %x\n", cmd, ls, ea, n, c->gpr[0]._u32[0]);
    if (ea + n > MEM || ls + n > 0x40000) { printf("DMA %x at %x, %u bytes\n", cmd, ea, n); exit(1); }
    if (ea >= 0x8000 && ea < 0x9000 && cmd == 32) { s_messages++; s_done = __builtin_bswap32(*(uint32_t*)(c->ls + ls + 4)); if (getenv("DMA")) printf("  message: %u bytes, %08x %u\n", n, *(uint32_t*)(c->ls + ls), __builtin_bswap32(*(uint32_t*)(c->ls + ls + 4))); }
    if (cmd & 0x40) memcpy(c->ls + ls, s_mem + ea, n); else memcpy(s_mem + ea, c->ls + ls, n);
}
#undef spu_wrch
#undef spu_rdch
int g_spu_wrch_diag, g_spu_rdch_diag, g_spu_ls_watch_n;
volatile int g_spu_direct = 1;
uint8_t g_spu_stack_reset_hint[1024];
SPU_THREAD_LOCAL void (*g_spu_trampoline_fn)(spu_context*);
_Atomic(uint64_t) g_spu_mfc_cache_gen;
void spu_wrch_mfc_dma(spu_context* c, uint32_t cmd) { s_ch[16] = c->mfc_lsa; s_ch[18] = c->mfc_eal; s_ch[19] = c->mfc_size; s_ch[21] = cmd; dma(c); }
void spu_wrch_mfc_tagupd(spu_context* c, uint32_t v) { (void)v; c->mfc_tag_status = c->mfc_tag_mask; }
void spu_wrch_mfc_getllar(spu_context* c) { (void)c; }
void spu_wrch_mfc_putllc(spu_context* c) { (void)c; }
void spu_wrch(spu_context* c, uint32_t ch, u128 v)
{
    if (ch < 32) s_ch[ch] = v._u32[0];
    if (ch == MFC_WrTagMask) c->mfc_tag_mask = v._u32[0];
    if (ch == MFC_Cmd) dma(c);
}
u128 spu_rdch(spu_context* c, uint32_t ch) { u128 v; static int n; if (getenv("DMA") && n++ < 60) printf("  read of channel %u at %x\n", ch, c->gpr[0]._u32[0]); memset(&v, 0, sizeof v); v._u32[0] = ch == MFC_RdAtomicStat ? 0 : c->mfc_tag_mask; return v; }
void spu_img_restore(spu_context* c, int32_t i) { (void)c; (void)i; }
void spu_ls_watch_slow(uint32_t a, int w, const uint8_t* p, uint32_t pc, uint32_t lr) { (void)a; (void)w; (void)p; (void)pc; (void)lr; }
uint32_t spu_rchcnt(spu_context* c, uint32_t ch) { (void)c; (void)ch; return 1; }
static uint32_t g_places(const uint8_t* m, uint32_t a) { uint32_t v; memcpy(&v, m + a, 4); return __builtin_bswap32(v); }
void spu_halt(spu_context* c)
{
    const uint8_t* const d = c->ls + (c->gpr[81]._u32[0] & 0x3FFFF);
    printf("round %d offset %x, angles %x, back %x: ", s_round, c->gpr[92]._u32[0], g_places(d, 0x138), g_places(d, 0x13C)); for (int i = 0; i < 52; i++) printf("%x ", g_places(c->ls + 0x13B80, 4 * i));
    printf("cluster of %u places, first %d last %d, share %x, r83 %x r84 %x; ", g_places(d, 0xC0), g_places(d, 0xB8), g_places(d, 0xBC), g_places(d, 0xD8), c->gpr[83]._u32[0], c->gpr[84]._u32[0]);
    printf("the old program halted at %x\n", c->pc); exit(1); }
void spu_stop(spu_context* c) { printf("the old program stopped, code %x\n", c->stop_code); exit(1); }

/* names the place where the old program hangs */
extern __declspec(dllimport) void* __stdcall CreateThread(void*, size_t, unsigned long (__stdcall*)(void*), void*, unsigned long, unsigned long*);
extern __declspec(dllimport) void __stdcall Sleep(unsigned long);
static unsigned long __stdcall watch(void* a)
{
    spu_context* const c = a;
    for (int last = -1;; last = s_round) {
        Sleep(2000);
        if (last == s_round) { printf("round %d hangs near", last); for (int i = 0; i < 12; i++) { printf(" %x(r0 %x)", c->pc, c->gpr[0]._u32[0]); Sleep(7); } printf("\n"); exit(1); }
    }
}
/* ---- made-up clusters ---- */
static uint32_t s_top, s_seed = 1;
static uint32_t rnd(uint32_t n) { s_seed = s_seed * 1664525u + 1013904223u; return (s_seed >> 8) % n; }
static float rf(float a, float b) { return a + (b - a) * (float)rnd(100001) / 100000.0f; }
static uint32_t room(uint32_t n) { const uint32_t a = s_top; s_top += (n + 511u) & ~127u; return a; }
static void w(uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(s_old + a, &v, 4); }
static void wf(uint32_t a, float f) { uint32_t v; memcpy(&v, &f, 4); w(a, v); }
static float gf(const uint8_t* m, uint32_t a) { uint32_t v; memcpy(&v, m + a, 4); v = __builtin_bswap32(v); float f; memcpy(&f, &v, 4); return f; }
static uint32_t g(const uint8_t* m, uint32_t a) { uint32_t v; memcpy(&v, m + a, 4); return __builtin_bswap32(v); }
static uint32_t curve_at(int what)     /* 0 numbers, 1 colours, 2 whole numbers */
{
    const uint32_t h = room(16), n = what == 1 ? 1u + rnd(14) : 1u + rnd(12), k = room(400), size = what == 1 ? 16u : 4u;
    const uint32_t times = what == 1 ? k + 16u * n : k, values = what == 1 ? k : k + 4u * n;
    float t = 0.0f;
    for (uint32_t i = 0; i < n; i++) { wf(times + 4u * i, t); t += rf(0.05f, 0.6f); }
    for (uint32_t i = 0; i < n * size / 4u; i++) if (what == 2) w(values + 4u * i, rnd(16)); else wf(values + 4u * i, what ? rf(0, 1) : rf(-1, 2));
    w(h, 0); w(h + 4, times); w(h + 8, values); w(h + 12, n);
    return h;
}
static void axes(uint32_t at, int turn)
{
    const float a = rf(-3, 3), b = rf(-1.4f, 1.4f);
    const float m[3][3] = { { cosf(a), 0, -sinf(a) }, { sinf(a) * sinf(b), cosf(b), cosf(a) * sinf(b) }, { sinf(a) * cosf(b), -sinf(b), cosf(a) * cosf(b) } };
    for (int r = 0; r < 4; r++) for (int k = 0; k < 4; k++)
        wf(at + 16u * r + 4u * k, r == 3 ? k == 3 ? 1.0f : turn ? 0.0f : rf(-20, 20) : k == 3 ? turn ? rf(-20, 20) : 0.0f : turn ? m[k][r] : m[r][k]);
}
int main(int argc, char** argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    extern void OLD_REGISTER(void); extern void OLD_MAIN(spu_context*);
    const char* elf = argv[1]; const int rounds = argc > 2 ? atoi(argv[2]) : 300;
    s_old = calloc(1, MEM); s_new = calloc(1, MEM);
    spu_context* c = _aligned_malloc(sizeof *c, 128);
    OLD_REGISTER(); CreateThread(0, 0, watch, c, 0, 0);
    FILE* f = fopen(elf, "rb"); static uint8_t image[1 << 20]; if (!f) return 1; fread(image, 1, sizeof image, f); fclose(f);
    unsigned combo[3][16] = { 0 }, bad[8] = { 0 }, clusters = 0, particles = 0, shown = 0; double far = 0;
    const char* const what[8] = { "position", "normals", "colour", "u v", "light share", "size", "angle", "time" };
    for (int round = 0; round < rounds; round++) {
        s_round = round; memset(s_old, 0, MEM); s_top = 0x10000;
        const uint32_t arg = room(112), n = 1u + rnd(MOST), list = room(32 * n), lights = rnd(4) ? room(4096) : 0;
        w(arg, n); w(arg + 4, list); w(arg + 8, 0x7000);
        w(0x7008, 16); w(0x700C, 64); w(0x7014, 0x8000); w(0x7018, ~0u); s_messages = s_done = 0; w(arg + 0x60, lights); axes(arg + 0x20, 0);
        for (uint32_t i = 0; lights && i < 1024; i++) wf(lights + 4 * i, rf(-0.7f, 0.9f));
        uint32_t at[MOST];
        for (uint32_t k = 0; k < n; k++) {
            const uint32_t d = at[k] = room(320), lit = rnd(2), count = 8u + rnd(lit ? 232 : 292);   /* the old program's own room: 240 lit, 300 flat */
            w(list + 32 * k, rnd(12) ? d : 0); w(list + 32 * k + 4, 1);
            for (uint32_t i = 0x20; i < 320; i += 4) w(d + i, 0);
            w(d + 0x28, rnd(2)); s_old[d + 0x34] = (uint8_t)rnd(2); axes(d + 0x40, 1);
            const float now = rf(2, 9);
            wf(d + 0x70, now); wf(d + 0x74, rf(0.2f, 3)); wf(d + 0x78, rf(0.2f, 3)); w(d + 0x7C, rnd(1u << 24) * 251u);
            const uint32_t pos = room(16 * count), birth = room(4 * count), start = room(4 * count), fx = room(4 * count), fy = room(4 * count), ang = room(4 * count), back = room(count + 16);
            for (uint32_t i = 0; i < count; i++) {
                for (int j = 0; j < 4; j++) wf(pos + 16 * i + 4 * j, j == 3 ? 1.0f : rf(-15, 15));
                wf(birth + 4 * i, now - rf(-0.2f, 6)); w(start + 4 * i, rnd(9)); wf(fx + 4 * i, rf(0.3f, 2)); wf(fy + 4 * i, rf(0.3f, 2));
                wf(ang + 4 * i, rf(-3.1f, 3.1f)); s_old[back + i] = (uint8_t)rnd(2);
            }
            w(d + 0xB0, pos); w(d + 0xB4, birth);
            const uint32_t a = rnd(count), b = rnd(count); w(d + 0xB8, a); w(d + 0xBC, rnd(3) && a > b ? a : b);
            w(d + 0xC0, count); s_old[d + 0xD0] = (uint8_t)rnd(2); w(d + 0xD4, room(220 * count + 64));
            wf(d + 0xD8, lit ? rf(0, 1) : -1.0f); s_old[d + 0xDC] = (uint8_t)(rnd(3) != 0); w(d + 0xE4, rnd(1024)); w(d + 0xE8, rnd(70) - 2u);
            w(d + 0xEC, curve_at(2)); wf(d + 0xF0, 0.25f); wf(d + 0xF4, 0.125f); w(d + 0xF8, 4); w(d + 0x100, 1u + rnd(31)); w(d + 0x104, start);
            w(d + 0x108, curve_at(1)); w(d + 0x10C, curve_at(0)); w(d + 0x110, fx); w(d + 0x118, curve_at(0)); w(d + 0x11C, fy);
            w(d + 0x124, curve_at(0)); wf(d + 0x130, now - (rnd(4) ? 0.033f : 0.0f)); w(d + 0x138, ang); w(d + 0x13C, back);
            clusters++;
        }
        if (s_top > MEM) { printf("too much\n"); return 1; }
        memcpy(s_new, s_old, MEM);
        memset(c, 0, sizeof *c); c->ls = c->ls_store;
        const uint32_t ph = __builtin_bswap32(*(uint32_t*)(image + 0x1C)), pn = image[0x2D];
        for (uint32_t i = 0; i < pn; i++) { uint32_t h[8]; memcpy(h, image + ph + 32 * i, 32); for (int j = 0; j < 8; j++) h[j] = __builtin_bswap32(h[j]); if (h[0] == 1) memcpy(c->ls + h[2], image + h[1], h[4]); }
        s_mem = s_old; c->gpr[1]._u32[0] = 0x3FFD0; c->gpr[3]._u32[1] = arg; c->gpr[0]._u32[0] = 0;
        c->host_depth = 1; c->steps = 1; OLD_MAIN(c); if (getenv("DMA")) { printf("main left at %x tf %p cmd %x size %u r7 %x\n", c->pc, (void*)g_spu_trampoline_fn, s_ch[21], c->mfc_size, c->gpr[7]._u32[0]); fflush(stdout); } spu_drain_call(c, 0);
        if (s_messages != (n + 9u) / 10u || s_done != n) { printf("round %d: %u clusters, %u messages, %u reported\n", round, n, s_messages, s_done); }
        ds2_particles p; ds2_particles_open(&p, s_new, arg, strstr(elf, "0004") != 0);
        for (uint32_t k = 0; k < p.clusters; k++) {
            const unsigned m = ds2_particles_cluster(&p, k); particles += m;
            if (!g(s_new, list + 32 * k)) continue;
            if (!m) printf("round %d cluster %u: nothing drawn\n", round, k);
            const uint32_t d = at[k], out = g(s_new, d + 0xD4), per = gf(s_new, d + 0xD8) < 0 ? 4 : 5;
            for (uint32_t v = 0; v < m * per; v++) {
                const uint32_t o = out + 44 * v; unsigned wrong = 0;
                for (int j = 0; j < 11; j++) {
                    if (j >= 3 && j <= 5) { const uint32_t a = g(s_old, o + 4 * j), b = g(s_new, o + 4 * j);
                        if (abs((int)(a << 21) - (int)(b << 21)) >> 21 > 1 || abs((int)(a >> 22) - (int)(b >> 22)) > 1) wrong |= 2; }
                    else if (j == 6) { for (int q = 0; q < 4; q++) if (abs(s_old[o + 24 + q] - s_new[o + 24 + q]) > 4 && abs(s_old[o + 24 + q] - s_new[o + 24 + q]) < 251) wrong |= 4; }
                    else { const double e = fabs((double)gf(s_old, o + 4 * j) - gf(s_new, o + 4 * j)); if (!(e < 0.03)) wrong |= j < 3 ? 1 : j < 9 ? 8 : j == 9 ? 16 : 32; else if (e > far) far = e; }
                }
                for (int j = 0; j < 8; j++) if (wrong >> j & 1) { bad[j]++; if (j < 3) combo[j][(per - 4) * 8 + (s_new[d + 0xDC] ? 4 : 0) + (s_new[d + 0x34] ? 2 : 0) + (s_new[d + 0xD0] ? 1 : 0)]++; }
                if (wrong && shown++ < 6) { printf("round %d cluster %u vertex %u of %u, %u each, sorted %u:\n", round, k, v, m * per, per, s_new[d + 0xD0]); printf("  world at %.4f %.4f %.4f, camera at %.4f %.4f %.4f, faces %u upright %u\n", gf(s_new, d + 0x4C), gf(s_new, d + 0x5C), gf(s_new, d + 0x6C), p.camera[3][0], p.camera[3][1], p.camera[3][2], s_new[d + 0xDC], s_new[d + 0x34]);
                    for (int s = 0; s < 2; s++) { const uint8_t* q = s ? s_new : s_old; printf("  %s %.4f %.4f %.4f | %x %x %x | %08x | %.4f %.4f %.3f %.4f\n", s ? "new" : "old", gf(q, o), gf(q, o + 4), gf(q, o + 8), g(q, o + 12), g(q, o + 16), g(q, o + 20), g(q, o + 24), gf(q, o + 28), gf(q, o + 32), gf(q, o + 36), gf(q, o + 40)); } }
            }
            for (uint32_t i = 0; i < g(s_new, d + 0xC0); i++) if (i < 300 && fabs(gf(s_old, g(s_old, d + 0x138) + 4 * i) - gf(s_new, g(s_new, d + 0x138) + 4 * i)) > 0.01 && ++bad[6] < 8) {
                const uint32_t ang = g(s_new, d + 0x138) + 4 * i, tc = g(s_new, d + 0x124); static uint8_t* was; (void)was;
                printf("angle %u of %u (%u..%u), sorted %u: old %.4f new %.4f, age %.4f, dt %.4f, kind %u, back %u, keys %u, last key %.4f\n", i, g(s_new, d + 0xC0), g(s_new, d + 0xB8), g(s_new, d + 0xBC), s_new[d + 0xD0], gf(s_old, ang), gf(s_new, ang),
                       gf(s_new, d + 0x70) - gf(s_new, g(s_new, d + 0xB4) + 4 * i), 0.0, g(s_new, d + 0xE4) >> 8 & 3, s_new[g(s_new, d + 0x13C) + i], g(s_new, tc + 12), gf(s_new, g(s_new, tc + 4) + 4 * (g(s_new, tc + 12) - 1))); }
            if (g(s_old, d + 0x130) != g(s_new, d + 0x130)) bad[7]++;
        }
    }
    printf("%u clusters, %u particles, largest difference %.6f; wrong:", clusters, particles, far);
    for (int i = 0; i < 8; i++) printf(" %u %s", bad[i], what[i]);
    printf("\nby lit, faces, upright, sorted:");
    for (int j = 0; j < 3; j++) { printf(" %s", what[j]); for (int i = 0; i < 16; i++) printf(" %u", combo[j][i]); }
    printf("\n");
    return 0;
}
