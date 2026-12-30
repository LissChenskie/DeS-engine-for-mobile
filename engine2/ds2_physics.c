/* See ds2_physics.h. DES_PHYSICS_LOG=1: every 500 steps the processor time of each stage. DES_PHYSICS_DUMP=<folder>: at step
 * DES_PHYSICS_AT (default 1500) the game's memory goes to physics.mem, records { address, size, bytes }, and the moving bodies
 * of the next 90 steps to physics.log, records { step, body, 288 bytes of its motion, taken before the step }. */
#define _GNU_SOURCE
#include "ds2_physics.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern uint8_t* vm_base;
enum { STAGES = 5, BEGIN = 0 };
static const char* const s_name[STAGES] = { "", "all jobs", "integrate", "broad", "narrow" };
static pthread_once_t s_once = PTHREAD_ONCE_INIT;
static int s_log, s_at = 1500;
static const char* s_dump;
static _Atomic uint64_t s_ns[STAGES], s_n[STAGES];

static uint32_t word(uint32_t a) { uint32_t v; memcpy(&v, vm_base + a, 4); return __builtin_bswap32(v); }
static uint64_t cpu(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }

static void start(void)
{
    const char* e = getenv("DES_PHYSICS_LOG"); s_log = e && *e != '0';
    s_dump = getenv("DES_PHYSICS_DUMP"); if (s_dump && !*s_dump) s_dump = NULL;
    e = getenv("DES_PHYSICS_AT"); if (e && atoi(e) > 0) s_at = atoi(e);
}

static FILE* file(const char* name) { char p[512]; snprintf(p, sizeof p, "%s/%s", s_dump, name); return fopen(p, "wb"); }

static void memory(void)
{
    FILE *f = file("physics.mem"), *m = fopen("/proc/self/maps", "r");
    static const uint8_t none[65536];
    char l[512]; uint64_t all = 0;
    const uintptr_t b = (uintptr_t)vm_base;
    while (f && m && fgets(l, sizeof l, m)) {
        unsigned long long lo, hi; char r;
        if (sscanf(l, "%llx-%llx %c", &lo, &hi, &r) != 3 || r != 'r' || hi <= b || lo >= b + 0xC0000000ull) continue;
        if (lo < b) lo = b;
        if (hi > b + 0xC0000000ull) hi = b + 0xC0000000ull;
        for (uint64_t a = lo; a < hi; a += 65536) {
            const uint32_t n = hi - a < 65536 ? (uint32_t)(hi - a) : 65536u, h[2] = { (uint32_t)(a - b), n };
            if (!memcmp((void*)(uintptr_t)a, none, n)) continue;
            fwrite(h, 4, 2, f); fwrite((void*)(uintptr_t)a, 1, n, f); all += n;
        }
    }
    if (f) fclose(f);
    if (m) fclose(m);
    fprintf(stderr, "[physics] memory kept: %llu MB\n", (unsigned long long)(all >> 20));
}

/* hkpWorld: +0x28 active islands { pointer, count }; an island: its bodies stand in an array; a body's motion is at +0xD0 */
static void bodies(FILE* f, uint32_t step, uint32_t world)
{
    const uint32_t list = word(world + 0x28), n = word(world + 0x2C);
    for (uint32_t i = 0; i < n && i < 4096; i++) {
        const uint32_t island = word(list + 4 * i);
        for (uint32_t at = 0x40; at <= 0x70; at += 4) {     /* the array of bodies: the first whose bodies point back here */
            const uint32_t p = word(island + at), k = word(island + at + 4);
            if (p < 0x10000 || p >= 0x40000000 || !k || k > 4096) continue;
            const uint32_t first = word(p);
            if (first < 0x10000 || first >= 0x40000000 || word(first + 0xB8) != island) continue;
            for (uint32_t j = 0; j < k; j++) { const uint32_t h[2] = { step, word(p + 4 * j) }; fwrite(h, 4, 2, f); fwrite(vm_base + h[1] + 0xD0, 1, 288, f); }
            break;
        }
    }
}

void ds2_physics_stage(int what, uint32_t r3, int end)
{
    static __thread uint64_t t_from[STAGES];
    pthread_once(&s_once, start);
    if (!s_log && !s_dump) return;
    if (end) { atomic_fetch_add(&s_ns[what], cpu() - t_from[what]); atomic_fetch_add(&s_n[what], 1u); return; }
    if (what == BEGIN) {
        atomic_fetch_add(&s_n[BEGIN], 1u);
        static FILE* log;
        const uint32_t step = (uint32_t)atomic_load(&s_n[BEGIN]), world = word(r3 + 0xC);
        if (s_dump && step == (uint32_t)s_at) {
            fprintf(stderr, "[physics] simulation %08x, world %08x, step %u\n", r3, world, step);
            memory(); log = file("physics.log");
        }
        if (log) { bodies(log, step, world); if (step >= (uint32_t)s_at + 90u) { fclose(log); log = NULL; fprintf(stderr, "[physics] bodies kept\n"); } }
        if (step && step % 500u == 0) {
            char l[400]; int k = 0;
            for (int i = 1; i < STAGES; i++) k += snprintf(l + k, sizeof l - (size_t)k, " %s %.2f ms (%.1f)", s_name[i], (double)atomic_exchange(&s_ns[i], 0) / 5e8, (double)atomic_exchange(&s_n[i], 0) / 500.0);
            fprintf(stderr, "[physics] a step:%s; %u active islands\n", l, word(world + 0x2C));
        }
    }
    t_from[what] = cpu();
}
