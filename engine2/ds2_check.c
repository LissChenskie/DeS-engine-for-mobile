/* ds2_check <trace>: runs the front (ds2_front.h) over a recording of the old SPU program (runtime/spu/ds2_trace.h) and compares.
 *
 * 1. The device block, at every snapshot. A command the front does not know is reported and its effect taken from the next
 *    snapshot, so one gap does not hide everything behind it.
 * 2. The GPU registers: the old program's command words, applied to a register file, against the front's, at the snapshots too. */
#define _CRT_SECURE_NO_WARNINGS
#include "ds2_front.h"
#include <stdio.h>
#include <stdlib.h>

static uint8_t* s_mem[1u << 20];                /* guest memory as far as the recording shows it, 4 KB pages */
static uint8_t s_tmp[65536];
static void guest_write(uint32_t ea, const uint8_t* p, uint32_t n)
{
    for (; n; n--, ea++, p++) {
        uint8_t** pg = &s_mem[ea >> 12];
        if (!*pg) *pg = calloc(1, 4096);
        (*pg)[ea & 4095u] = *p;
    }
}
static const uint8_t* mem(void* u, uint32_t ea, uint32_t n)
{
    (void)u;
    if (n > sizeof s_tmp) return NULL;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t* pg = s_mem[(ea + i) >> 12];
        if (!pg) return NULL;
        s_tmp[i] = pg[(ea + i) & 4095u];
    }
    return s_tmp;
}
/* Every register's values in the order they were given out, equal neighbours joined: independent of when either side writes. */
typedef struct { uint32_t* v; unsigned n, room; } seq;
static seq s_old[2048], s_new[2048];
static void add(seq* q, uint32_t v)
{
    if (q->n && q->v[q->n - 1] == v) return;
    if (q->n == q->room) q->v = realloc(q->v, (q->room = q->room ? q->room * 2 : 64) * 4u);
    q->v[q->n++] = v;
}
static void out(void* u, uint32_t m, uint32_t v) { (void)u; add(&s_new[m >> 2 & 2047], v); }

/* the registers ds2_state.c gives out */
static int state_register(uint32_t m)
{
    return (m >= 0x304 && m <= 0x37C && m != 0x344) || (m >= 0x380 && m <= 0x388) || m == 0xA6C || m == 0xA70 || m == 0xA74 || m == 0x1478 ||
           (m >= 0x1828 && m <= 0x1830) || m == 0x183C || m == 0x1D7C || m == 0x1D60 || m == 0x1FF0 || m == 0x1FF8 || m == 0x1FF4 || m == 0x8E4 || (m >= 0xB40 && m < 0xB80) || m == 0x1DAC || m == 0x1DB0 || (m >= 0x1A00 && m < 0x1C00) || (m >= 0x1840 && m < 0x1880) || (m >= 0x900 && m < 0x980) || m == 0x1EE4 || m == 0x1EE8;
}
/* Draw by draw: what is drawn, and every known register as it stands then. The old program's side is kept, the front's compared later. */
typedef struct { uint32_t reg[2048]; uint8_t set[2048]; uint32_t prim, count; uint32_t constant[2048]; uint8_t cset[2048]; unsigned patches; ds2_draw d; } moment;
static unsigned s_verbose;                    /* ds2_check <trace> <draw>: everything about 16 draws */
static moment *s_od, *s_nd;
static unsigned s_on, s_nn;
static uint32_t s_oreg[2048];
static uint8_t s_oset[2048], s_ocset[2048];
static uint32_t s_oconst[2048], s_load, s_patch_to, s_patch_x, s_patch_n;
static struct { uint32_t at, v; } s_patch[4000000];                         /* the old program's writes into fragment programs */
static unsigned s_patches;
#define MAX_DRAWS 2000u                       /* 16 MB a side; the first three frames */
static void old_register(uint32_t m, uint32_t v)
{
    if (m == 0x630Cu) s_patch_to = v;
    if (m == 0xA304u) { s_patch_x = v & 0xFFFFu; s_patch_n = 0; }
    if (m >= 0xA400u && m < 0xA410u && s_patches < 4000000u) {
        s_patch[s_patches].at = s_patch_to + 4u * (s_patch_x + s_patch_n++);
        s_patch[s_patches++].v = v << 16 | v >> 16;
    }
    if (m >= 0x2000u) return;
    if (m == 0x1EFCu) { s_load = 4u * v; return; }
    if (m >= 0x1F00u && m < 0x1F80u) { if (s_load < 2048u) { s_oconst[s_load] = v; s_ocset[s_load++] = 1; } return; }
    s_oreg[m >> 2] = v; s_oset[m >> 2] = 1;
    if (s_on > MAX_DRAWS) return;
    if (m == 0x1808 && v) { s_od[s_on].prim = v; s_od[s_on].count = 0; memcpy(s_od[s_on].reg, s_oreg, sizeof s_oreg); memcpy(s_od[s_on].set, s_oset, sizeof s_oset);
        memcpy(s_od[s_on].constant, s_oconst, sizeof s_oconst); memcpy(s_od[s_on].cset, s_ocset, sizeof s_ocset); s_od[s_on].patches = s_patches; }
    if (m == 0x1808 && !v && s_od[s_on].prim) s_on++;
    if (m == 0x1824 || m == 0x1814) s_od[s_on].count += (v >> 24) + 1u;
}
static void new_draw(void* u, const ds2_draw* d)
{
    const ds2_front* const f = u;
    if (s_nn >= MAX_DRAWS) return;
    moment* const o = &s_nd[s_nn++];
    memcpy(o->reg, f->reg, sizeof o->reg);
    o->prim = d->primitive; o->count = d->count; o->d = *d; o->patches = f->fragment_code;
    memcpy(o->constant, f->vertex_constant, sizeof o->constant);
    for (uint32_t i = 0; i < 16; i++) {
        const ds2_attribute* const a = &d->attribute[i];
        const int on = d->attributes >> i & 1;
        o->reg[(0x1740 >> 2) + i] = on ? a->type | (uint32_t)a->components << 4 | (uint32_t)a->stride << 8 : 2u;
        o->reg[(0x1680 >> 2) + i] = !on ? 0 : d->carried ? 0xFFFFFFFFu : a->address | (uint32_t)a->main_memory << 31;
    }
}

/* The old program's command words: header (count << 18 | method), values; a packet may go on in the next piece. */
static uint32_t s_left, s_method, s_at, s_step, s_strange, s_to;
static void parse_words(uint32_t ea, const uint8_t* p, uint32_t n)
{
    if (ea != s_at) s_left = 0;
    s_at = ea + n;
    for (uint32_t i = 0; i + 4 <= n; i += 4) {
        const uint32_t w = ds2_be32(p + i);
        if (s_to) { if (ea + i != s_to) continue; s_to = 0; }
        if (s_left) { if (s_method < 0x2000u) add(&s_old[s_method >> 2], w);
                      old_register(s_method, w);    /* above: other engines, the memory copies */
                      s_method += s_step; s_left--; }
        else if (!w || (w & 0xA0000003u)) {
            if ((w & 0xE0000003u) == 0x20000000u) s_to = (w & 0x1FFFFFFCu) + 0x1AC00000u;     /* a jump, over data or to the next block */
            else s_strange += w != 0;
        }
        else { s_left = w >> 18 & 0x7FFu; s_method = w & 0xFFFCu; s_step = w & 0x40000000u ? 0 : 4; }
    }
}
/* The last 16 bytes of a piece may be sent again, filled up: they wait for the next one. */
static void old_words(uint32_t ea, const uint8_t* p, uint32_t n)
{
    static uint8_t tail[16];
    static uint32_t tail_ea;
    if (tail_ea && ea != tail_ea) parse_words(tail_ea, tail, 16);
    tail_ea = 0;
    if (n >= 16u) { n -= 16u; memcpy(tail, p + n, 16); tail_ea = ea + n; }
    if (n) parse_words(ea, p, n);
}
static int differs_in(const moment* a, const moment* b, uint32_t i)
{
    const uint32_t m = i << 2;
    const int fmt = m >= 0x1740 && m < 0x1780, adr = m >= 0x1680 && m < 0x16C0;
    if (!(fmt || adr || state_register(m)) || a->reg[i] == b->reg[i] || !a->set[i]) return 0;
    return !(adr && (b->reg[i] == 0xFFFFFFFFu || b->reg[i + 0x30] == 2u));
}
static unsigned differ(const moment* a, const moment* b)
{
    unsigned d = a->prim != b->prim || a->count != b->count ? 5000u : 0;
    for (uint32_t i = 0; i < 2048; i++) d += differs_in(a, b, i);
    return d;
}
static unsigned compare_draws(void)
{
    static uint32_t by[2048];
    uint32_t* const code = calloc(0x4000000u, 4); uint8_t* const known = calloc(0x4000000u, 1);
    unsigned done = 0, vgood = 0, vbad = 0, fgood = 0, fbad = 0, fnone = 0;
    unsigned o = 0, n = 0, extra = 0, bad = 0, good = 0;
    /* the old stream starts with draws from before the recording: find where the front's first 60 are */
    for (unsigned t = 0, best = 0; t + 60 < s_on && t < 1500; t++) {
        unsigned same = 0;
        for (unsigned k = 0; k < 60 && k < s_nn; k++) same += s_od[t + k].prim == s_nd[k].prim && s_od[t + k].count == s_nd[k].count;
        if (same > best) { best = same; o = t; }
    }
    printf("the front's first draw is the old program's %u\n", o);
    for (; n < s_nn && o < s_on; o++) {
        const moment *a = &s_od[o], *b = &s_nd[n];
        if (a->prim != b->prim || a->count != b->count) { if (extra++ < 6) printf("  old draw %u (%u, %u) is not the front's %u (%u, %u)\n", o, a->prim, a->count, n, b->prim, b->count); continue; }
        unsigned d = differ(a, b);
        if (d && o + 1 < s_on && differ(a + 1, b) < d) { extra++; continue; }      /* one of the old program's own between equal ones */
        d = 0;
        unsigned vd = 0;
        for (uint32_t i = 0; i < 2048; i++)
            if (a->cset[i] && a->constant[i] != b->constant[i] && !vd++ && vbad < 6)
                printf("  draw %u: vertex constant %u.%u old %08X front %08X\n", n, i / 4, i & 3, a->constant[i], b->constant[i]);
        if (vd) vbad++; else vgood++;
        for (; done < a->patches; done++) { const uint32_t q = s_patch[done].at >> 2 & 0x3FFFFFFu; code[q] = s_patch[done].v; known[q] = 1; }
        for (uint32_t i = 0; i < 4u * b->d.fragment_constants; i++) {
            const uint32_t q = (b->patches + b->d.fragment_constant[i / 4].at + 4u * (i & 3u)) >> 2 & 0x3FFFFFFu, v = b->d.fragment_constant[i / 4].value[i & 3];
            if (!known[q]) { fnone++; continue; }
            if (code[q] == v) { fgood++; continue; }
            if (fbad++ < 6) printf("  draw %u: fragment constant at %08X old %08X front %08X\n", n, q << 2, code[q], v);
        }
        for (uint32_t i = 0; i < 2048; i++) {
            const uint32_t m = i << 2;
            if (!differs_in(a, b, i)) continue;
            d++;
            if (s_verbose ? n >= s_verbose && n < s_verbose + 16u : by[i]++ == 0 && bad < 400) printf("  draw %u: %04X old %08X front %08X\n", n, m, a->reg[i], b->reg[i]);
        }
        if (s_verbose && n >= s_verbose && n < s_verbose + 16u) printf(" draw %u (%u, %u) old %u: %u differ; texture %08X %08X blend %08X\n", n, a->prim, a->count, o, d, a->reg[0x1A00 >> 2], b->reg[0x1A00 >> 2], a->reg[0x318 >> 2]);
        if (d) bad++; else good++;
        n++;
    }
    printf("vertex constants: %u draws the same, %u not; fragment constants: %u values the same, %u not, %u never seen\n", vgood, vbad, fgood, fbad, fnone);
    printf("draws: %u the same in every known register, %u not, %u old ones left out\n", good, bad, extra);
    return bad;
}
static unsigned compare_registers(void)
{
    unsigned wrong = 0, between = 0, extra = 0, same = 0, values = 0;
    for (uint32_t i = 0; i < 2048; i++) {
        const seq *o = &s_old[i], *w = &s_new[i];
        if (!state_register(i << 2) || (!o->n && w->n < 2)) continue;   /* never changed */
        /* the front starts by giving out everything, the old program knew its first values */
        unsigned skip = 0, k = 0;
        while (o->n && skip < 3u && skip < w->n && w->v[skip] != o->v[0]) skip++;
        if (skip == 3u || skip == w->n) skip = w->n && o->n && w->v[0] != o->v[0];
        while (k < o->n && k + skip < w->n && o->v[k] == w->v[k + skip]) k++;
        if (k == o->n && w->n - skip - k <= 4u) {      /* the recording ends before the old program's last block is out */ same++; values += k; continue; }
        /* Commands that are not written yet put values of their own in between: are all of the front's there, in order? */
        unsigned at = 0, j = skip;
        for (; j < w->n; j++, at++) {
            while (at < o->n && o->v[at] != w->v[j]) at++;
            if (at == o->n) break;
        }
        if (w->n - j <= 4u) { between++; extra += o->n - (j - skip); continue; }
        if (wrong++ < 16)
            printf("  %04X: old %u values, front %u, differ at %u: old %08X front %08X\n", i << 2, o->n, w->n - skip, k,
                   k < o->n ? o->v[k] : 0, k + skip < w->n ? w->v[k + skip] : 0);
    }
    printf("registers of state: %u the same (%u values), %u with %u values of others between them, %u differ; %u other words\n",
           same, values, between, extra, wrong, s_strange);
    return wrong;
}

typedef struct { char kind; uint8_t cmd; uint32_t a, b, n; const uint8_t* p; } rec;
static uint8_t* s_file; static size_t s_len;
static int next(size_t* at, rec* r)
{
    if (*at + 16u > s_len) return 0;
    const uint8_t* h = s_file + *at;
    r->kind = (char)h[0]; r->cmd = h[1];
    memcpy(&r->a, h + 4, 4); memcpy(&r->b, h + 8, 4); memcpy(&r->n, h + 12, 4);
    if (*at + 16u + r->n > s_len) return 0;
    r->p = h + 16; *at += 16u + r->n;
    return 1;
}

int main(int argc, char** argv)
{
    FILE* fp = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!fp) { fprintf(stderr, "ds2_check <trace>\n"); return 2; }
    s_verbose = argc > 2 ? (unsigned)atoi(argv[2]) : 0;
    fseek(fp, 0, SEEK_END); s_len = (size_t)ftell(fp); rewind(fp);
    s_file = malloc(s_len);
    if (fread(s_file, 1, s_len, fp) != s_len || memcmp(s_file, "DS2T", 4)) { fprintf(stderr, "not a trace\n"); return 2; }
    const size_t head = 12u + 2048u + 0x40000u;
    static ds2_front f;
    static uint8_t device[DS2_DEVICE_BYTES];
    f.dev = device; f.constants_dirty = 1;
    f.out = out; f.mem = mem; f.draw = new_draw; f.user = &f;
    s_od = calloc(MAX_DRAWS + 2u, sizeof *s_od); s_nd = calloc(MAX_DRAWS + 2u, sizeof *s_nd);
    static uint32_t count[256], bad[256], differs[DS2_DEVICE_BYTES / 4];
    size_t at = head;
    rec r;
    unsigned commands = 0, snaps = 0, clean = 0, draws = 0, words = 0;
    int begun = 0;
    uint32_t dev = 0;

    /* A command's data is read (G) after the command (C): look ahead to the next command for it. */
    while (next(&at, &r)) {
        if (r.kind == 'L') {
            snaps++;
            dev = ds2_be32(r.p + 0x13390) & 0x3FFFFu;
            if (dev + DS2_DEVICE_BYTES > 0x40000u) { printf("device block at %05X?\n", dev); return 1; }
            if (begun) {
                unsigned n = 0;
                for (uint32_t i = 0; i < DS2_DEVICE_BYTES; i += 4)
                    if (memcmp(f.dev + i, r.p + dev + i, 4)) {
                        if (n++ < 6 && snaps < 12)
                            printf("  snapshot %u: +%04X front %08X old %08X\n", snaps, i, ds2_be32(f.dev + i), ds2_be32(r.p + dev + i));
                        differs[i / 4]++;
                    }
                clean += !n;
            }
            memcpy(f.dev, r.p + dev, DS2_DEVICE_BYTES);
            if (!begun) f.dirty = DS2_ALL_STATE | DS2_TEXTURES | DS2_VERTEX_TEXTURES;
            begun = 1;
        } else if (r.kind == 'C') {
            const uint8_t cmd = r.p[3];
            uint8_t e[16];
            memcpy(e, r.p, 16);
            commands++; count[cmd]++;
            draws += cmd >= 31 && cmd <= 34;
            guest_write(r.a, r.p, r.n);
            size_t look = at; rec g;
            while (next(&look, &g) && g.kind != 'C') if (g.kind == 'G') guest_write(g.b, g.p, g.n);
            if (begun && !(cmd >= 31 && cmd <= 34 ? ds2_draw_command(&f, e, r.a) : ds2_state_command(&f, e, r.a))) bad[cmd]++;
        } else if (r.kind == 'P' && r.a >= 0x13600u && r.a < 0x1B600u) {      /* its two command buffers, not patched shaders */
            words += r.n / 4u;
            old_words(r.b, r.p, r.n);
        }
    }
    printf("%u commands, %u draws, %u snapshots, %u of them without a difference, %u words put\n", commands, draws, snaps, clean, words);
    for (int i = 0; i < 256; i++) if (count[i]) printf("command %2d: %7u%s\n", i, count[i], bad[i] ? "   not handled" : "");
    const unsigned wrong = compare_draws() + compare_registers();
    unsigned shown = 0;
    for (uint32_t i = 0; i < DS2_DEVICE_BYTES / 4u && shown < 24; i++)
        if (differs[i]) { printf("+%04X differs in %u snapshots\n", i * 4u, differs[i]); shown++; }
    return wrong || clean + 1u < snaps;
}
