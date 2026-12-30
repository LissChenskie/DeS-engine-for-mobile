#include "ds2_live.h"
#include "ds2_front.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32                                     /* ds2_live_check.c */
#include <windows.h>
#define usleep(us) Sleep(1)
extern uint8_t* vm_base;
#else
#include <unistd.h>
extern uint8_t* vm_base __attribute__((visibility("hidden")));
#endif
extern void rsx_draw_engine_fragment_constants(uint32_t place, const uint32_t* at_and_values, uint32_t n);
extern void rsx_draw_engine_vertex_constants(const uint32_t* number_and_values, uint32_t n);
extern void rsx_draw_engine_carried(uint32_t at, const void* data, uint32_t bytes);
extern void rsx_draw_engine_state(const uint32_t (*method_and_value)[2], uint32_t n);
extern void rsx_draw_engine_elements(uint32_t primitive, uint32_t indexed, uint32_t first, uint32_t count);
extern void rsx_draw_engine_method(uint32_t method, uint32_t arg);
extern void rsx_draw_engine_method_run(uint32_t sb, uint32_t method, int incr, const uint32_t* be, uint32_t count);

/* One draw in the ring: this, then registers { method, value }, vertex constants { number, four words }, fragment constants
 * { where, four words }. */
typedef struct {
    uint64_t end;                                 /* the ring is free up to here when the draw is done */
    uint32_t registers, constants, patches;
    uint32_t vertex_code, vertex_instructions;    /* code 0: the program stays */
    uint32_t fragment_code;
    uint32_t primitive, first, count, indexed;    /* count 0: state only */
    uint32_t carried;                             /* bytes, last in the record */
} rec;

#define RING (16u << 20)
#define LARGEST (65536u + DS2_CARRIED_LARGEST)    /* more than 900 registers, 512 constants and 128 patches */
#define CARRIED 0x0F000000u                       /* the offset in main memory where the engine is told to see carried data: it keeps 28 bits of a vertex offset */
static uint8_t* s_ring;
static uint64_t s_head;
static _Atomic uint64_t s_tail;
static ds2_front s_f;
static uint32_t (*s_regs)[2];
static uint32_t s_n, s_forget = 1;
static unsigned long long s_draws, s_values, s_constants, s_waits;

int ds2_live_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("DES_ENGINE2");
        on = !(e && e[0] == '0') && (s_ring = malloc(RING)) != NULL;
        fprintf(stderr, "[engine 2] %s\n", on ? "draws" : "off");
    }
    return on;
}

unsigned ds2_live_parts(void)
{
    static int parts = -1;
    if (parts < 0) { const char* e = getenv("DES_ENGINE2_PARTS"); parts = e && *e ? atoi(e) & 7 : 7; }
    return (unsigned)parts;
}

static void out(void* u, uint32_t m, uint32_t v) { (void)u; s_regs[s_n][0] = m; s_regs[s_n++][1] = v; }
static const uint8_t* mem(void* u, uint32_t ea, uint32_t n) { (void)u; (void)n; return ea >= 0x10000u ? vm_base + ea : NULL; }

void ds2_live_other_command(uint32_t cmd) { if (cmd < 5u || cmd > 34u || (cmd >= 24u && cmd <= 30u)) s_forget = 1; }

static uint32_t ls32(const uint8_t* ls, uint32_t a) { return ds2_be32(ls + (a & 0x3FFFCu)); }
static void set32(uint8_t* ls, uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(ls + (a & 0x3FFFCu), &v, 4); }

uint32_t ds2_live_state(uint8_t* ls, const uint8_t* e, uint32_t at)
{
    const uint32_t cmd = e[3];
    if (cmd < 5u || cmd > 23u || cmd == 22u) return 0;
    ds2_front* const f = &s_f;
    f->dev = ls + (ls32(ls, 0x13540) & 0x3FFF0u);
    f->mem = mem;
    f->dirty = 0;
    const uint32_t used = ds2_state_command(f, e, at), d = f->dirty, shadow = ls32(ls, 0x13550);
    if (!used) return 0;
    /* the flags where the old program keeps them: its own code for targets reads them, and so does the next draw */
    if (d & DS2_ALL_STATE) set32(ls, shadow, ls32(ls, shadow) | (d & DS2_ALL_STATE));
    if (d & DS2_TEXTURES) set32(ls, shadow + 0x10, 1);
    if (d & DS2_VERTEX_TEXTURES) set32(ls, shadow + 0x20, 1);
    if (d & DS2_VIEWPORT) memset(ls + ((shadow + 0x30u) & 0x3FFF0u), 0xFF, 16);
    if (cmd == 19u) memset(ls + ((shadow + 0x40u) & 0x3FFF0u), 0xFF, 16);
    return used;
}

void ds2_live_draw(uint8_t* ls, uint32_t cmd, uint32_t carried)
{
    ds2_front* const f = &s_f;
    const uint32_t shadow = ls32(ls, 0x13550), at = ls32(ls, 0x13500);
    f->dev = ls + (ls32(ls, 0x13540) & 0x3FFF0u);
    f->out = out; f->mem = mem;

    /* room for the largest draw, in one piece */
    uint64_t head = s_head;
    if (RING - head % RING < LARGEST) head += RING - head % RING;
    for (unsigned spins = 0; head + LARGEST - atomic_load_explicit(&s_tail, memory_order_acquire) > RING; spins++) {
        if (!spins) s_waits++;
        usleep(200);
        if (spins == 10000u) fprintf(stderr, "[engine 2] the drawing thread takes nothing for 2 s\n");
    }
    rec* const r = (rec*)(s_ring + head % RING);
    memset(r, 0, sizeof *r);
    s_regs = (uint32_t (*)[2])(r + 1);
    s_n = 0;

    /* What the old program's small commands marked: words of flags at the head of its shadow. */
    uint32_t dirty = ls32(ls, shadow) & DS2_ALL_STATE;
    if (ls32(ls, shadow + 0x10)) dirty |= DS2_TEXTURES;
    if (ls32(ls, shadow + 0x20)) dirty |= DS2_VERTEX_TEXTURES;
    set32(ls, shadow, 0); set32(ls, shadow + 0x10, 0); set32(ls, shadow + 0x20, 0);
    f->constants_dirty = ls32(ls, shadow + 0x40) != 0;
    set32(ls, shadow + 0x40, 0);
    if (s_forget) {
        s_forget = 0;
        dirty = DS2_ALL_STATE | DS2_TEXTURES | DS2_VERTEX_TEXTURES;
        memset(f->known, 0, sizeof f->known);
        memset(f->vertex_program, 0xFF, sizeof f->vertex_program);
        f->constants_given = 0;
    }
    f->dirty = dirty;

    ds2_draw d;
    f->carried = carried ? CARRIED : 0;
    const uint8_t* const e = ls + (at & 0x3FFF0u);
    if (!ds2_prepare(f, &d, e)) return;
    if (cmd == 31 || cmd == 33 || carried) {
        r->primitive = d.primitive; r->first = d.first; r->count = d.count; r->indexed = d.indexed;
    } else {
        /* The old code sets the attributes of a draw that carries its vertices: make its shadow of them differ from everything. */
        for (uint32_t i = 0; i < 16; i++) { memset(ls + ((shadow + 0x1B70u + 16u * i) & 0x3FFF0u), 0xFF, 16); f->known[(0x1740 >> 2) + i] = f->known[(0x1680 >> 2) + i] = 0; }
        f->known[0x181C >> 2] = f->known[0x1820 >> 2] = f->known[0x1714 >> 2] = 0;
    }
    r->registers = s_n;
    if (f->vertex_code_new) { r->vertex_code = f->vertex_code; r->vertex_instructions = f->vertex_instructions; f->vertex_code_new = 0; }
    uint32_t* w = (uint32_t*)(s_regs + s_n);
    for (uint32_t i = 0; i < DS2_VERTEX_CONSTANTS; i++) {
        if (!f->constant_changed[i]) continue;
        f->constant_changed[i] = 0;
        *w++ = i; memcpy(w, f->vertex_constant[i], 16); w += 4;
        r->constants++;
    }
    r->fragment_code = f->fragment_code;
    r->patches = d.fragment_constants;
    memcpy(w, d.fragment_constant, d.fragment_constants * sizeof d.fragment_constant[0]);
    w += 5u * d.fragment_constants;
    if (carried) {
        /* the queue's memory is the game's again as soon as the command is done: a copy, and zeros for reads past the last vertex */
        const uint32_t n = ((uint32_t)e[0] << 16 | (uint32_t)e[1] << 8 | e[2]) & ~3u;
        memcpy(w, vm_base + carried, n);
        memset((uint8_t*)w + n, 0, 16);
        r->carried = n + 16u;
        w += n / 4u + 4u;
    }
    const uint32_t used = ((uint32_t)((uint8_t*)w - (uint8_t*)r) + 15u) & ~15u;
    r->end = head + used;
    s_head = r->end;

    /* the mark, where the old program's write pointer is */
    const uint32_t put = ls32(ls, 0x13388);
    atomic_thread_fence(memory_order_release);
    set32(ls, put, 1u << 18 | DS2_MARK);
    set32(ls, put + 4u, (uint32_t)(head >> 4));
    set32(ls, 0x13388, put + 8u);

    s_values += r->registers; s_constants += r->constants;
    if ((++s_draws & 0x3FFFu) == 0)
        fprintf(stderr, "[engine 2] %llu draws, %.1f registers and %.1f constants a draw, %llu waits\n", s_draws,
                (double)s_values / (double)s_draws, (double)s_constants / (double)s_draws, s_waits);
}

void ds2_live_take(uint32_t value)
{
    if (!s_ring) return;
    atomic_thread_fence(memory_order_acquire);
    const rec* const r = (const rec*)(s_ring + ((uint64_t)value << 4) % RING);
    const uint32_t (*reg)[2] = (const uint32_t (*)[2])(r + 1);
    rsx_draw_engine_state(reg, r->registers);
    static long long log_at = -2, taken;                                       /* DS2_LOG=<n>: 60 draws from the n-th */
    if (log_at == -2) { const char* e = getenv("DS2_LOG"); log_at = e && *e ? atoll(e) : -1; }
    if (++taken >= log_at && log_at >= 0 && taken < log_at + 60) {
        const uint32_t* const c = (const uint32_t*)(reg + r->registers) + 5u * r->constants;
        fprintf(stderr, "[ds2] %lld prim %u first %u count %u indexed %u carried %u regs %u consts %u code %x fp %x patches %u:", taken, r->primitive, r->first,
                r->count, r->indexed, r->carried, r->registers, r->constants, r->vertex_code, r->fragment_code, r->patches);
        for (uint32_t i = 0; i < r->registers && i < 40u; i++) fprintf(stderr, " %x=%x", reg[i][0], reg[i][1]);
        if (r->carried) { fprintf(stderr, " | data"); for (uint32_t i = 0; i < 24u && i < r->carried / 4u; i++) fprintf(stderr, " %08x", __builtin_bswap32(c[5u * r->patches + i])); }
        fprintf(stderr, "\n");
    }
    if (r->vertex_code) {
        rsx_draw_engine_method(0x1E9C, 0);
        const uint32_t* const code = (const uint32_t*)(vm_base + r->vertex_code);
        for (uint32_t i = 0; i < 4u * r->vertex_instructions; i += 32u)
            rsx_draw_engine_method_run(0, 0xB80, 1, code + i, 4u * r->vertex_instructions - i < 32u ? 4u * r->vertex_instructions - i : 32u);
    }
    const uint32_t* w = (const uint32_t*)(reg + r->registers);
    rsx_draw_engine_vertex_constants(w, r->constants);
    w += 5u * r->constants;
    if (r->fragment_code) rsx_draw_engine_fragment_constants(r->fragment_code & 0x1FFFFFFCu, w, r->patches);
    if (r->carried) rsx_draw_engine_carried(CARRIED, w + 5u * r->patches, r->carried);
    if (r->count) rsx_draw_engine_elements(r->primitive, r->indexed, r->first, r->count);
    if (r->carried) rsx_draw_engine_carried(0, NULL, 0);
    atomic_store_explicit(&s_tail, r->end, memory_order_release);
}
