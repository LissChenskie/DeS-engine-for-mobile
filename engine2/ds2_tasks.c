/* See ds2_tasks.h.
 *
 * A particle task is a row of clusters. Whoever works on it takes a run of them at once, its length by the particles in it: a
 * share of what is left, so long runs first and short ones at the end. Taking a run is one atomic step, a finished run one
 * more; counts are each thread's own and go into the totals when it leaves. The game is told how far the row is drawn: the
 * thread that finds nobody telling does it, also for those that finish meanwhile, and nobody waits for it. */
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
/* runtime: libs/video/rsx_engine_particles.h */
extern int des_particles_wanted(uint32_t out);
extern uint32_t* des_particles_room(uint32_t words, uint64_t* pos);
extern void des_particles_note(uint32_t out, uint32_t count, uint32_t lit, int job, uint64_t pos);

#define HELPERS  2u
#define CLUSTERS 640u
#define OPEN     4u
#define SMALLEST 160u        /* particles: below this a run is not worth its atomic step */

typedef struct {
    ds2_particles p;
    uint32_t queue, workers;
    uint32_t before[CLUSTERS + 1u];          /* the particles in the clusters before this one, and a little for each cluster */
    _Alignas(64) _Atomic uint32_t next;      /* first cluster nobody has taken */
    _Alignas(64) _Atomic uint32_t finished;  /* runs finished and not yet told of; who raises it from 0 does the telling */
    _Atomic uint16_t end[CLUSTERS];          /* of a finished run, at its first cluster */
    uint32_t told;                           /* the game knows of these; only the teller's */
    _Alignas(64) _Atomic uint32_t particles, helped;
    unsigned guests;                         /* helpers inside; under s_lock */
} work;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  s_more = PTHREAD_COND_INITIALIZER, s_gone = PTHREAD_COND_INITIALIZER;
static work*           s_open[OPEN];
static pthread_once_t  s_once = PTHREAD_ONCE_INIT;
static int             s_which = ~0;
static _Atomic uint64_t s_tasks, s_drawn, s_ns, s_helped, s_runs, s_messages;

/* How long a kind of job takes, for the log: one job in 32 is timed and counts for all of them. On the Galaxy A51 a look at
 * the clock costs 2.3 us, and there are thousands of jobs a second (runtime/platform/ps3_fast_clock.h). */
static uint64_t now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }

static __thread uint32_t s_lap;
static inline uint64_t begin(void) { return (s_lap++ & 31u) ? 0u : now(); }
static inline uint64_t lap(uint64_t t0) { return t0 ? 32u * (now() - t0) : 0u; }

/* A kind of job's numbers, kept by the thread and added to the totals now and then. */
#define KEEP 64u
typedef struct { uint32_t jobs, left; uint64_t ns; } tally;
typedef struct { _Atomic uint64_t jobs, left, ns; } totals;
/* 1: the totals have passed a multiple of `every` (or are the first): time for a line in the log. */
static int count(tally* t, totals* all, uint64_t ns, int done, uint64_t every, uint64_t out[3])
{
    t->jobs++; t->left += !done; t->ns += ns;
    if (t->jobs < KEEP && atomic_load_explicit(&all->jobs, memory_order_relaxed)) return 0;
    const uint64_t was = atomic_fetch_add_explicit(&all->jobs, t->jobs, memory_order_relaxed);
    out[0] = was + t->jobs;
    out[1] = atomic_fetch_add_explicit(&all->ns, t->ns, memory_order_relaxed) + t->ns;
    out[2] = atomic_fetch_add_explicit(&all->left, t->left, memory_order_relaxed) + t->left;
    memset(t, 0, sizeof *t);
    return was == 0u || was / every != out[0] / every;
}

/* The run that starts at `first` is drawn. In order: the game takes the count as "all up to here". */
static void tell(work* w, uint32_t first, uint32_t end)
{
    atomic_store_explicit(&w->end[first], (uint16_t)end, memory_order_release);
    uint32_t seen = atomic_fetch_add(&w->finished, 1u) + 1u;
    if (seen != 1u) return;                                      /* somebody is telling and will look again */
    for (;;) {
        uint32_t to = w->told;
        for (uint32_t e; to < w->p.clusters && (e = atomic_load_explicit(&w->end[to], memory_order_acquire)) != 0u;) to = e;
        if (to != w->told) {
            w->told = to;
            const uint32_t message[4] = { (uint32_t)w->p.placed, to, 0, 0 };
            if (w->queue) des_spurs_queue_push(w->queue, message);
            atomic_fetch_add_explicit(&s_messages, 1u, memory_order_relaxed);
        }
        if (atomic_compare_exchange_strong(&w->finished, &seen, 0u)) return;      /* else more have finished: seen is their number */
    }
}
/* The next run: its first cluster, and `*end`. 0 = nothing left. */
static int take_run(work* w, uint32_t* first, uint32_t* end)
{
    const uint32_t n = w->p.clusters, *const before = w->before;
    uint32_t a = atomic_load_explicit(&w->next, memory_order_relaxed), b;
    do {
        if (a >= n) return 0;
        uint32_t want = (before[n] - before[a]) / (2u * w->workers);
        if (want < SMALLEST) want = SMALLEST;
        for (b = a + 1u; b < n && before[b + 1u] - before[a] <= want; b++) { }
    } while (!atomic_compare_exchange_weak_explicit(&w->next, &a, b, memory_order_relaxed, memory_order_relaxed));
    *first = a; *end = b;
    return 1;
}
/* One cluster: a job for the video chip where the draw that reads it can take one, else its vertices. */
static uint32_t cluster(const ds2_particles* p, uint32_t n)
{
    static _Thread_local uint32_t t_job[16384];
    ds2_particles_drawn d;
    const int known = ds2_particles_what(p, n, &d);
    if (known && des_particles_wanted(d.out)) {
        uint64_t pos;
        const uint32_t words = ds2_particles_job(p, n, t_job, sizeof t_job / 4u, 0, &d);
        uint32_t* const to = words ? des_particles_room(words, &pos) : 0;
        if (to) {                                            /* built aside: the mapped memory is slow to read back */
            ds2_particles_job_at(t_job, (uint32_t)(pos % (1u << 20)));
            memcpy(to, t_job, words * 4u);
            des_particles_note(d.out, d.count, d.lit, 1, pos);
            return d.count;
        }
    }
    const uint32_t many = ds2_particles_cluster(p, n);
    if (known && many) des_particles_note(d.out, d.count, d.lit, 0, 0);
    return many;
}
static void draw(work* w, int guest)
{
    uint32_t particles = 0, clusters = 0, runs = 0;
    for (uint32_t a, b; take_run(w, &a, &b); runs++) {
        for (uint32_t n = a; n < b; n++) particles += cluster(&w->p, n);
        clusters += b - a;
        tell(w, a, b);
    }
    if (!runs) return;
    atomic_fetch_add_explicit(&w->particles, particles, memory_order_relaxed);
    atomic_fetch_add_explicit(&s_runs, runs, memory_order_relaxed);
    if (guest) atomic_fetch_add_explicit(&s_helped, clusters, memory_order_relaxed);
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
        draw(w, 1);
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
    static _Thread_local work w;
    ds2_particles_open(&w.p, mem, argument, placed);
    const uint32_t n = w.p.clusters;
    if (n > CLUSTERS) return 0;
    if (!n) return 1;
    const uint64_t t0 = begin();
    uint32_t q; memcpy(&q, mem + argument + 8, 4);
    w.queue = __builtin_bswap32(q);
    w.told = 0; w.guests = 0; w.workers = 1u + HELPERS;
    w.before[0] = 0;
    for (uint32_t i = 0; i < n; i++) w.before[i + 1u] = w.before[i] + 4u + ds2_particles_weight(&w.p, i);
    for (uint32_t i = 0; i < n; i++) atomic_store_explicit(&w.end[i], 0, memory_order_relaxed);
    atomic_store(&w.finished, 0u); atomic_store(&w.particles, 0u); atomic_store(&w.next, 0u);
    unsigned place = OPEN;
    if (w.before[n] > 2u * SMALLEST) {                           /* else done before a helper is awake */
        pthread_mutex_lock(&s_lock);
        for (unsigned i = 0; i < OPEN && place == OPEN; i++) if (!s_open[i]) { s_open[i] = &w; place = i; }
        if (place < OPEN) pthread_cond_broadcast(&s_more);
        pthread_mutex_unlock(&s_lock);
    }
    draw(&w, 0);
    if (place < OPEN) {
        pthread_mutex_lock(&s_lock);
        s_open[place] = 0;                                       /* no new helper; those inside finish their run */
        while (w.guests) pthread_cond_wait(&s_gone, &s_lock);
        pthread_mutex_unlock(&s_lock);
    }
    const uint64_t drawn = atomic_fetch_add(&s_drawn, atomic_load(&w.particles)) + atomic_load(&w.particles);
    const uint64_t took = lap(t0), ns = atomic_fetch_add(&s_ns, took) + took, k = atomic_fetch_add(&s_tasks, 1u) + 1u;
    if (k == 1u || k % 2000u == 0u)
        fprintf(stderr, "[engine2] particles: %llu tasks, %.0f particles, %.2f ms, %.1f runs and %.1f messages each, clusters drawn by helpers %llu\n",
                (unsigned long long)k, (double)drawn / (double)k, (double)ns / (double)k / 1e6, (double)atomic_load(&s_runs) / (double)k,
                (double)atomic_load(&s_messages) / (double)k, (unsigned long long)atomic_load(&s_helped));
    return 1;
}

/* The program spu_0009 fetches jobs from Havok's queue and calls this for each: `at` = the job in its local store. */
int ds2_animation_job(const uint8_t* store, uint32_t at, int combine)
{
    extern uint8_t* vm_base;
    static totals all; static _Thread_local tally mine; uint64_t t[3];
    pthread_once(&s_once, start);
    if (!(s_which & 2)) return 0;
    const uint64_t t0 = begin();
    const uint8_t* const job = store + (at & 0x3FFFFu);
    const int done = combine ? ds2_animation_combine(vm_base, job) : ds2_animation_sample(vm_base, job);
    if (count(&mine, &all, lap(t0), done, 20000u, t)) {
        uint32_t kept[2]; ds2_animation_kept(kept);
        fprintf(stderr, "[engine2] animation: %llu jobs, %.3f ms each, %llu left to the old program, %u frames kept, %u unpacked\n",
                (unsigned long long)t[0], (double)t[1] / (double)t[0] / 1e6, (unsigned long long)t[2], kept[0], kept[1]);
    }
    return done;
}

/* The program spu_0003 has fetched its parameters: +0 the number of groups, +4 their list, +16 the wind. Moved here, the
 * number becomes 0 and the program goes straight on to its end, where it starts the task that draws the particles. */
int ds2_movement_job(uint8_t* parameters)
{
    extern uint8_t* vm_base;
    static totals all; static _Thread_local tally mine; uint64_t t[3];
    uint32_t groups, list;
    pthread_once(&s_once, start);
    memcpy(&groups, parameters, 4); memcpy(&list, parameters + 4, 4);
    groups = __builtin_bswap32(groups); list = __builtin_bswap32(list);
    if (!(s_which & 4) || !groups) return 0;
    const uint64_t t0 = begin();
    const int done = ds2_movement(vm_base, list, groups, parameters + 16);
    if (done) memset(parameters, 0, 4);
    if (count(&mine, &all, lap(t0), done, 2000u, t))
        fprintf(stderr, "[engine2] movement: %llu jobs, %.3f ms each, %llu left to the old program\n",
                (unsigned long long)t[0], (double)t[1] / (double)t[0] / 1e6, (unsigned long long)t[2]);
    return done;
}

/* The synthesizer (spu_0010) asks for one group of voices. */
int ds2_sound_job(uint8_t* store, uint32_t group, uint32_t samples)
{
    extern uint8_t* vm_base;
    static totals all; static _Thread_local tally mine; uint64_t t[3];
    pthread_once(&s_once, start);
    if (!(s_which & 8)) return 0;
    const uint64_t t0 = begin();
    const int done = ds2_sound_group(vm_base, store, group & 0x3FFFFu, samples);
    if (count(&mine, &all, lap(t0), done, 50000u, t))
        fprintf(stderr, "[engine2] sound: %llu groups of voices, %u samples, %.3f ms each, %llu left to the old program\n",
                (unsigned long long)t[0], samples, (double)t[1] / (double)t[0] / 1e6, (unsigned long long)t[2]);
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
