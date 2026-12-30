/* ds2_live_check <trace>: the link between front and drawing thread (ds2_live.c), run without the phone. The recording's commands go
 * through ds2_live_draw on a local store of the old program, each mark through ds2_live_take, and the drawing side's registers,
 * constants, patched programs and draws are compared with a plain front that ds2_check has compared with the old program. */
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "ds2_front.h"
#include "ds2_live.h"

uint8_t* vm_base;
static void touch(uint32_t ea, uint32_t n) { VirtualAlloc(vm_base + ea, n, MEM_COMMIT, PAGE_READWRITE); }

/* the drawing side */
static uint32_t s_reg[2048], s_const[512][4], s_vp[2048], s_load, s_vload, s_first, s_count, s_indexed, s_elements, s_other;
void rsx_draw_engine_method(uint32_t m, uint32_t v)
{
    if (m >= 0x2000u) { s_other++; return; }
    if (m == 0x1EFCu) { s_load = v; return; }
    if (m >= 0x1F00u && m < 0x1F80u) { s_const[(s_load + (m - 0x1F00u) / 16u) & 511u][m >> 2 & 3] = v; return; }
    if (m == 0x1E9Cu) { s_vload = 0; return; }
    if (m >= 0xB80u && m < 0xC00u) { s_vp[s_vload++ & 2047u] = v; return; }
    s_reg[m >> 2] = v;
}
void rsx_draw_engine_method_run(uint32_t sb, uint32_t m, int incr, const uint32_t* be, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) rsx_draw_engine_method(sb | (incr ? m + 4 * i : m), ds2_be32(be + i));
}
static uint32_t s_place, s_patches; static ds2_draw s_got;
void rsx_draw_engine_fragment_constants(uint32_t place, const uint32_t* v, uint32_t n) { s_place = place; s_patches = n; memcpy(s_got.fragment_constant, v, 20u * n); }
static const uint8_t* s_behind; static uint32_t s_behind_n, s_turn; static int s_same;
void rsx_draw_engine_carried(uint32_t at, const void* data, uint32_t bytes)
{
    if (bytes) s_same = s_behind && at == 0x0F000000u && bytes == s_behind_n + 16u && !memcmp(data, s_behind, s_behind_n);
}
void rsx_draw_engine_vertex_constants(const uint32_t* c, uint32_t n) { for (; n; n--, c += 5) memcpy(s_const[c[0] & 511u], c + 1, 16); }
void rsx_draw_engine_state(const uint32_t (*r)[2], uint32_t n) { for (uint32_t i = 0; i < n; i++) rsx_draw_engine_method(r[i][0], r[i][1]); }
static uint32_t s_prim;
void rsx_draw_engine_elements(uint32_t primitive, uint32_t indexed, uint32_t first, uint32_t count) { s_prim = primitive; s_indexed = indexed; s_first = first; s_count = count; s_elements++; }

static ds2_front R;                                  /* the reference */
static ds2_draw s_want;
static void none(void* u, uint32_t m, uint32_t v) { (void)u; (void)m; (void)v; }
static void want(void* u, const ds2_draw* d) { (void)u; s_want = *d; }
static const uint8_t* mem(void* u, uint32_t ea, uint32_t n) { (void)u; if (ea < 0x10000u) return NULL; touch(ea, n); return vm_base + ea; }

static uint8_t ls[0x40000];
static uint32_t get(uint32_t a) { return ds2_be32(ls + a); }
static void set(uint32_t a, uint32_t v) { v = _byteswap_ulong(v); memcpy(ls + a, &v, 4); }

typedef struct { char kind; uint32_t a, b, n; const uint8_t* p; } rec;
static uint8_t* s_file; static size_t s_len;
static int next(size_t* at, rec* r)
{
    if (*at + 16u > s_len) return 0;
    const uint8_t* h = s_file + *at;
    r->kind = (char)h[0];
    memcpy(&r->a, h + 4, 4); memcpy(&r->b, h + 8, 4); memcpy(&r->n, h + 12, 4);
    if (*at + 16u + r->n > s_len) return 0;
    r->p = h + 16; *at += 16u + r->n;
    return 1;
}

int main(int argc, char** argv)
{
    FILE* fp = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!fp) return 2;
    FILE* const dump = argc > 2 ? fopen(argv[2], "w") : NULL;     /* what each draw gives its fragment program */
    fseek(fp, 0, SEEK_END); s_len = (size_t)ftell(fp); rewind(fp);
    s_file = malloc(s_len);
    if (fread(s_file, 1, s_len, fp) != s_len) return 2;
    vm_base = VirtualAlloc(NULL, 1ull << 32, MEM_RESERVE, PAGE_READWRITE);
    _putenv("DES_ENGINE2=1");
    if (!vm_base || !ds2_live_on()) return 2;
    static uint8_t device[DS2_DEVICE_BYTES];
    R.dev = device; R.out = none; R.draw = want; R.mem = mem;
    size_t at = 12u + 2048u + 0x40000u;
    rec r;
    int begun = 0;
    unsigned carried = 0, draws = 0, state = 0, bad_reg = 0, bad_const = 0, bad_patch = 0, bad_draw = 0, bad_code = 0, shown = 0;
    while (next(&at, &r)) {
        if (r.kind == 'L') {
            if (!begun) { memcpy(ls, r.p, sizeof ls); memcpy(device, ls + (get(0x13540) & 0x3FFF0u), sizeof device); R.dirty = 0x7F; }
            begun = 1;
        }
        if (r.kind != 'C') continue;
        touch(r.a, r.n); memcpy(vm_base + r.a, r.p, r.n);
        size_t look = at; rec g;
        while (next(&look, &g) && g.kind != 'C') if (g.kind == 'G') { touch(g.b, g.n); memcpy(vm_base + g.b, g.p, g.n); }
        if (!begun) continue;
        const uint32_t cmd = r.p[3], shadow = get(0x13550);
        ds2_live_other_command(cmd);
        if (cmd < 31 || cmd > 34) {                  /* the old program's small commands: the device and the flags */
            ds2_live_state(ls, r.p, r.a);
            if (cmd == 19) R.constants_dirty = 1;
            ds2_state_command(&R, r.p, r.a);
            continue;
        }
        memcpy(ls + get(0x13500), r.p, 16);
        set(0x13388, get(0x13380) + 0x400u);
        const uint32_t put = get(0x13388), before = s_elements;
        s_vload = 0;
        const uint32_t behind = cmd == 32 || cmd == 34 ? ds2_be32(r.p) >> 8 : 0u;
        const int gives = behind && (++s_turn & 3u);            /* every fourth: state only, as when the old program emits it */
        if (behind) touch(r.a + 16u, behind);
        s_behind = gives ? vm_base + r.a + 16 : NULL; s_behind_n = behind;
        R.carried = gives ? 0x0F000000u : 0u;
        ds2_draw_command(&R, r.p, r.a);              /* first: it brings in the memory both read */
        if (dump && s_want.fragment_constants) {     /* place, elements, blending, constants: { offset, value } with their numbers */
            const uint8_t* const p = R.dev + 0x4A0;
            const uint8_t* const list = mem(NULL, ds2_be32(p + 0x1C) + 16u * s_want.fragment_constants, 8u * s_want.fragment_constants);
            fprintf(dump, "D %x %u %x %u", R.fragment_code, s_want.count, R.reg[0x310 >> 2], s_want.fragment_constants);
            for (uint32_t i = 0; i < s_want.fragment_constants; i++) {
                const uint32_t* const v = s_want.fragment_constant[i].value;
                fprintf(dump, " %x:%x:%x,%x,%x,%x", ds2_be32(list + 8 * i) & 255u, s_want.fragment_constant[i].at, v[0], v[1], v[2], v[3]);
            }
            fprintf(dump, "\n");
        }
        ds2_live_draw(ls, cmd, gives ? r.a + 16u : 0u);
        if (get(0x13388) != put + 8u || get(put) != (1u << 18 | DS2_MARK)) { printf("no mark\n"); return 1; }
        R.constants_dirty = 0;
        if (R.vertex_code) touch(R.vertex_code, 16u * R.vertex_instructions + 128u);
        ds2_live_take(get(put + 4u));
        const int real = !behind || gives;
        if (gives) { carried++; if (!s_same) bad_draw++; s_same = 0; }
        if (real) draws++; else state++;
        if (s_elements - before != (unsigned)real || (real && (s_prim != s_want.primitive || s_count != s_want.count || s_first != s_want.first || s_indexed != s_want.indexed))) bad_draw++;
        if (gives) for (uint32_t i = 0; i < 16u; i++)      /* the engine keeps 28 bits of a vertex offset: all of it must fit */
            if ((s_reg[(0x1740 >> 2) + i] >> 4 & 15u) && (s_reg[(0x1680 >> 2) + i] & 0x70000000u)) { bad_draw++; break; }
        unsigned n = 0;
        for (uint32_t i = 0; i < 2048u; i++) {
            const uint32_t m = i << 2;
            if (!R.known[i] || R.reg[i] == s_reg[i]) continue;
            if (!real && ((m >= 0x1680 && m < 0x1780) || m == 0x1714 || m == 0x181C || m == 0x1820)) continue;
            if (!n++ && shown++ < 12) printf("  draw %u (command %u): %04X is %08X, should be %08X\n", draws + state, cmd, m, s_reg[i], R.reg[i]);
        }
        bad_reg += n != 0;
        bad_const += memcmp(s_const, R.vertex_constant, sizeof s_const) != 0;
        if (s_vload) for (uint32_t i = 0; i < 4u * R.vertex_instructions && i < 2048u; i++) if (s_vp[i] != ds2_be32(vm_base + R.vertex_code + 4 * i)) { bad_code++; break; }
        if (s_want.fragment_constants && (s_place != (R.fragment_code & 0x1FFFFFFCu) || s_patches != s_want.fragment_constants ||
                                          memcmp(s_got.fragment_constant, s_want.fragment_constant, 20u * s_patches))) bad_patch++;
    }
    printf("%u carried; %u draws and %u states through the ring; wrong: %u registers, %u vertex constants, %u vertex programs, %u fragment constants, %u draws\n",
           carried, draws, state, bad_reg, bad_const, bad_code, bad_patch, bad_draw);
    return bad_reg || bad_const || bad_code || bad_patch || bad_draw;
}
