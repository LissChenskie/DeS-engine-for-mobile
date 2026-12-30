/* See ds2_tasks.h. A task's parts are drawn by the thread that got it and by two helpers, whoever is free. */
#include "ds2_tasks.h"
#include "ds2_animation.h"
#include "ds2_movement.h"
#include "ds2_particles.h"
#include "ds2_sound.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <time.h>

/* runtime: libs/spurs/cellSpurs.c */
extern int des_spurs_queue_push(uint32_t queue, const uint32_t words[4]);
extern void ps3_hot_unpin(void);

#define HELPERS 2u
#define BATCH   10u          /* the game is told of every ten clusters, as the SPU program did */
#define BATCHES 64u
#define OPEN    4u

typedef struct {
    ds2_particles p;
    uint32_t batches, queue, told;           /* told: batches the game knows of; under s_lock */
    _Atomic uint32_t next, left[BATCHES], particles;
    unsigned guests;                         /* helpers inside; under s_lock */
} work;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  s_more = PTHREAD_COND_INITIALIZER, s_gone = PTHREAD_COND_INITIALIZER;
static work*           s_open[OPEN];
static pthread_once_t  s_once = PTHREAD_ONCE_INIT;
static int             s_which = ~0;
static _Atomic uint64_t s_tasks, s_drawn, s_ns, s_helped;

static uint64_t now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }

/* In order: the game takes the count as "all up to here". */
static void tell(work* w)
{
    pthread_mutex_lock(&s_lock);
    while (w->told < w->batches && !atomic_load(&w->left[w->told])) {
        const uint32_t done = (w->told + 1u) * BATCH, message[4] = { (uint32_t)w->p.placed, done < w->p.clusters ? done : w->p.clusters, 0, 0 };
        if (w->queue) des_spurs_queue_push(w->queue, message);
        w->told++;
    }
    pthread_mutex_unlock(&s_lock);
}
static unsigned draw(work* w)
{
    unsigned took = 0;
    for (uint32_t n; (n = atomic_fetch_add(&w->next, 1u)) < w->p.clusters; took++) {
        atomic_fetch_add_explicit(&w->particles, ds2_particles_cluster(&w->p, n), memory_order_relaxed);
        if (atomic_fetch_sub(&w->left[n / BATCH], 1u) == 1u) tell(w);
    }
    return took;
}
static work* waiting(void)
{
    for (unsigned i = 0; i < OPEN; i++) if (s_open[i] && atomic_load(&s_open[i]->next) < s_open[i]->p.clusters) return s_open[i];
    return 0;
}
static void* helper(void* a)
{
    (void)a;
    prctl(PR_SET_NAME, "des helper");
    ps3_hot_unpin();                          /* made by a job thread, which may sit on one core */
    pthread_mutex_lock(&s_lock);
    for (;;) {
        work* const w = waiting();
        if (!w) { pthread_cond_wait(&s_more, &s_lock); continue; }
        w->guests++;
        pthread_mutex_unlock(&s_lock);
        atomic_fetch_add_explicit(&s_helped, draw(w), memory_order_relaxed);
        pthread_mutex_lock(&s_lock);
        if (--w->guests == 0u) pthread_cond_broadcast(&s_gone);
    }
    return 0;
}
static void start(void)
{
    const char* const e = getenv("DES_NATIVE_TASKS");
    if (e) s_which = atoi(e);
    for (unsigned i = 0; s_which && i < HELPERS; i++) {
        pthread_t t;
        if (pthread_create(&t, 0, helper, 0) == 0) pthread_detach(t);
    }
}
static int particles(uint8_t* mem, uint32_t argument, int placed)
{
    work w;
    memset(&w, 0, sizeof w);
    ds2_particles_open(&w.p, mem, argument, placed);
    const uint32_t n = w.p.clusters;
    if (n > BATCH * BATCHES) return 0;
    if (!n) return 1;
    const uint64_t t0 = now();
    uint32_t q; memcpy(&q, mem + argument + 8, 4);
    w.queue = __builtin_bswap32(q);
    w.batches = (n + BATCH - 1u) / BATCH;
    for (uint32_t b = 0; b < w.batches; b++) atomic_init(&w.left[b], b + 1u < w.batches ? BATCH : n - b * BATCH);
    unsigned place = OPEN;
    if (n > 1u) {
        pthread_mutex_lock(&s_lock);
        for (unsigned i = 0; i < OPEN && place == OPEN; i++) if (!s_open[i]) { s_open[i] = &w; place = i; }
        if (place < OPEN) pthread_cond_broadcast(&s_more);
        pthread_mutex_unlock(&s_lock);
    }
    draw(&w);
    if (place < OPEN) {
        pthread_mutex_lock(&s_lock);
        s_open[place] = 0;                                       /* no new helper; those inside finish their cluster */
        while (w.guests) pthread_cond_wait(&s_gone, &s_lock);
        pthread_mutex_unlock(&s_lock);
    }
    const uint64_t drawn = atomic_fetch_add(&s_drawn, atomic_load(&w.particles)) + atomic_load(&w.particles);
    const uint64_t ns = atomic_fetch_add(&s_ns, now() - t0) + (now() - t0), k = atomic_fetch_add(&s_tasks, 1u) + 1u;
    if (k == 1u || k % 2000u == 0u)
        fprintf(stderr, "[engine2] particles: %llu tasks, %.0f particles and %.2f ms each, clusters drawn by helpers %llu\n",
                (unsigned long long)k, (double)drawn / (double)k, (double)ns / (double)k / 1e6, (unsigned long long)atomic_load(&s_helped));
    return 1;
}

/* The program spu_0009 fetches jobs from Havok's queue and calls this for each: `at` = the job in its local store. */
int ds2_animation_job(const uint8_t* store, uint32_t at, int combine)
{
    extern uint8_t* vm_base;
    static _Atomic uint64_t jobs, left, ns;
    pthread_once(&s_once, start);
    if (!(s_which & 2)) return 0;
    const uint64_t t0 = now();
    const uint8_t* const job = store + (at & 0x3FFFFu);
    const int done = combine ? ds2_animation_combine(vm_base, job) : ds2_animation_sample(vm_base, job);
    if (!done) atomic_fetch_add(&left, 1u);
    const uint64_t all = atomic_fetch_add(&ns, now() - t0) + (now() - t0), k = atomic_fetch_add(&jobs, 1u) + 1u;
    if (k == 1u || k % 20000u == 0u)
        fprintf(stderr, "[engine2] animation: %llu jobs, %.3f ms each, %llu left to the old program\n",
                (unsigned long long)k, (double)all / (double)k / 1e6, (unsigned long long)atomic_load(&left));
    return done;
}

/* The program spu_0003 has fetched its parameters: +0 the number of groups, +4 their list, +16 the wind. Moved here, the
 * number becomes 0 and the program goes straight on to its end, where it starts the task that draws the particles. */
int ds2_movement_job(uint8_t* parameters)
{
    extern uint8_t* vm_base;
    static _Atomic uint64_t jobs, left, ns;
    uint32_t count, list;
    pthread_once(&s_once, start);
    memcpy(&count, parameters, 4); memcpy(&list, parameters + 4, 4);
    count = __builtin_bswap32(count); list = __builtin_bswap32(list);
    if (!(s_which & 4) || !count) return 0;
    const uint64_t t0 = now();
    const int done = ds2_movement(vm_base, list, count, parameters + 16);
    if (done) memset(parameters, 0, 4); else atomic_fetch_add(&left, 1u);
    const uint64_t all = atomic_fetch_add(&ns, now() - t0) + (now() - t0), k = atomic_fetch_add(&jobs, 1u) + 1u;
    if (k == 1u || k % 2000u == 0u)
        fprintf(stderr, "[engine2] movement: %llu jobs, %.3f ms each, %llu left to the old program\n",
                (unsigned long long)k, (double)all / (double)k / 1e6, (unsigned long long)atomic_load(&left));
    return done;
}

/* The synthesizer (spu_0010) asks for one group of voices. */
int ds2_sound_job(uint8_t* store, uint32_t group, uint32_t count)
{
    extern uint8_t* vm_base;
    static _Atomic uint64_t jobs, left, ns;
    pthread_once(&s_once, start);
    if (!(s_which & 8)) return 0;
    const uint64_t t0 = now();
    const int done = ds2_sound_group(vm_base, store, group & 0x3FFFFu, count);
    if (!done) atomic_fetch_add(&left, 1u);
    const uint64_t all = atomic_fetch_add(&ns, now() - t0) + (now() - t0), k = atomic_fetch_add(&jobs, 1u) + 1u;
    if (k == 1u || k % 50000u == 0u)
        fprintf(stderr, "[engine2] sound: %llu groups of voices, %u samples, %.3f ms each, %llu left to the old program\n",
                (unsigned long long)k, count, (double)all / (double)k / 1e6, (unsigned long long)atomic_load(&left));
    return done;
}

int ds2_task(uint8_t* mem, int image, uint32_t argument)
{
    if ((image != 5 && image != 6) || !argument) return 0;       /* spu_0004, spu_0005 */
    pthread_once(&s_once, start);
    static _Atomic unsigned told;
    if (atomic_fetch_add(&told, 1u) < 6u) {
        uint32_t w[8]; memcpy(w, mem + argument, 32);
        fprintf(stderr, "[engine2] task of program %d at %08x: %08x %08x %08x %08x, native %d\n", image - 1, argument, __builtin_bswap32(w[0]), __builtin_bswap32(w[1]), __builtin_bswap32(w[2]), __builtin_bswap32(w[3]), s_which);
    }
    return (s_which & 1) ? particles(mem, argument, image == 5) : 0;
}
