// Android entry point: SDLActivity loads libmain.so and calls SDL_main on its "SDLThread". This does what
// PLAY.bat does before it starts the game -- the environment, the HDD1 cache wipe, the log
// files -- and then runs the boot harness's main (runtime/ppu/tests/boot_main.cpp, compiled with
// main=ds_boot_main for this build) on the EBOOT.
//
// Everything lives in the app's external files folder, /sdcard/Android/data/<package>/files (no storage
// permission needed; adb push puts the game there):
//
//   files/game/PS3_GAME/USRDIR/EBOOT.elf   the game, from your own disc (SETUP.bat game decrypt);
//                                          else /sdcard/DemonsSoulsRecomp/game (android/termux_build.sh)
//                                          or the app's folder on an SD card (GameStorage.java)
//   files/hdd0 hdd1 gamedata no_flash      the console's drives and the saves (made here when missing)
//   files/logs/last_run_out.txt, last_run_err.txt   stdout / stderr of the run (the previous run: *_prev.txt)
//   files/launcher.ini                     the first screen's choices (LauncherActivity), KEY=VALUE lines
//   files/game_bossrush, files/bossrush    boss rush's changed files and its timer font and saves
//                                          (android/push_bossrush.sh; DES_BOSS_RUSH=1)
//   files/des.ini                          optional KEY=VALUE lines that override the settings below
//                                          (lines starting with # are comments; KEY= with nothing unsets)
//
// Settings: as play.sh with DES_FPS=30, DES_MOVIES=0 (PS3_NO_SAIL: no FFmpeg on Android yet), full screen,
// DES_SKIP_INTRO=1. A thread logs the process's peak and current resident memory (VmHWM / VmRSS) every
// 10 s to the game log and to logcat (tag "DeS").
#include "ps3emu/ab_test.h"
#include <cerrno>
#include <sys/resource.h>
#include <android/log.h>
#include <jni.h>
#include <SDL.h>

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <ftw.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <string>

int ds_boot_main(int argc, char** argv);
extern "C" void des_screen_init(void);                  // des_screen.c
extern "C" int vk_android_in_background(void);          // rsx_vulkan_backend.c
extern "C" unsigned ppu_boot_frames_presented(void);   // boot_main.cpp: frames shown at a guest flip
extern "C" void ps3_pad_touch_set(uint32_t buttons, uint32_t sticks);   // cellPad.c: port 0's touch source

// The on-screen controls (TouchControls.java) hand their state over here on every change: the PS3 button
// mask (CELL_PAD_CTRL_*) and the two sticks packed lx | ly << 8 | rx << 16 | ry << 24 (128 = centre).
// FpsView.java: frames shown so far, -1 = DES_SHOW_FPS=0
extern "C" __attribute__((visibility("default"))) JNIEXPORT jlong JNICALL
Java_io_github_timboat_desrecomp_FpsView_frames(JNIEnv*, jclass) {
    const char* e = getenv("DES_SHOW_FPS");
    return e && *e == '0' ? -1 : (jlong)ppu_boot_frames_presented();
}

// A finger in the game's menus: cellPad.c, ps3_pad_touch_menu
extern "C" int ps3_pad_touch_menu(int what, float x, float y, int w, int h);
extern "C" __attribute__((visibility("default"))) JNIEXPORT jint JNICALL
Java_io_github_timboat_desrecomp_TouchControls_nativeMenu(JNIEnv*, jclass, jint what, jfloat x, jfloat y, jint w, jint h) {
    return ps3_pad_touch_menu(what, x, y, w, h);
}

extern "C" __attribute__((visibility("default"))) JNIEXPORT void JNICALL
Java_io_github_timboat_desrecomp_TouchControls_nativeTouchPad(JNIEnv*, jclass, jint buttons, jint sticks) {
    ps3_pad_touch_set((uint32_t)buttons, (uint32_t)sticks);
}   // boot_main.cpp's main (C++ linkage: main=ds_boot_main)

#define TAG "DeS"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

namespace {

int rm_entry(const char* path, const struct stat*, int, struct FTW*) { return remove(path); }

// Opens what the game made to adb too (folders rwx, files rw for everyone), so saves can be pushed in
// and pulled out: the app's own files are otherwise its uid's alone (drwxr-s---), which the shell user
// adb runs as cannot write into. Only the app and adb can reach this folder anyway.
int open_entry(const char* path, const struct stat* st, int type, struct FTW*) {
    chmod(path, type == FTW_D || type == FTW_DP ? 0777 : (st->st_mode & 0777) | 0666);
    return 0;
}
void open_up(const std::string& dir) { nftw(dir.c_str(), open_entry, 16, FTW_PHYS); }

void rm_rf(const std::string& dir) { nftw(dir.c_str(), rm_entry, 16, FTW_DEPTH | FTW_PHYS); }

// The plain files of one folder into another. False when one could not be copied.
bool copy_files(const std::string& from, const std::string& to) {
    DIR* d = opendir(from.c_str());
    if (!d) return false;
    bool ok = true;
    std::string buf(1 << 20, 0);
    while (struct dirent* e = readdir(d)) {
        const std::string a = from + "/" + e->d_name, b = to + "/" + e->d_name;
        struct stat st;
        if (stat(a.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
        FILE* in = fopen(a.c_str(), "rb"); FILE* out = in ? fopen(b.c_str(), "wb") : nullptr;
        size_t n;
        while (in && out && (n = fread(&buf[0], 1, buf.size(), in)) > 0) if (fwrite(&buf[0], 1, n, out) != n) ok = false;
        if (!in || !out || ferror(in)) ok = false;
        if (in) fclose(in);
        if (out && fclose(out) != 0) ok = false;
    }
    closedir(d);
    return ok;
}

void mkdirs(const std::string& dir) {
    for (size_t i = 1; i <= dir.size(); i++)
        if (i == dir.size() || dir[i] == '/') mkdir(dir.substr(0, i).c_str(), 0775);
}

bool exists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0; }

// des.ini: KEY=VALUE per line, applied before the defaults (which never overwrite what it set).
void apply_ini(const std::string& path) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        char* s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '#' || *s == ';' || *s == '\n' || *s == '\r' || !*s) continue;
        s[strcspn(s, "\r\n")] = 0;
        char* eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char* k = s; char* e = eq; while (e > k && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        const char* v = eq + 1; while (*v == ' ' || *v == '\t') v++;
        setenv(k, *v ? v : "\x01", 1);   // "\x01": unset, and the default stays off (clear_unset_markers)
        LOGI("des.ini: %s=%s", k, v);
    }
    fclose(f);
}

// A default: only when des.ini did not set (or unset) the variable.
void def(const char* k, const char* v) { setenv(k, v, 0); }

// Drops the des.ini "unset" markers once the defaults are in.
void clear_unset_markers() {
    std::string drop;
    for (char** e = environ; *e; e++) {
        const char* eq = strchr(*e, '=');
        if (eq && eq[1] == '\x01' && !eq[2]) drop.append(*e, eq - *e).push_back('\n');
    }
    size_t a = 0, b;
    while ((b = drop.find('\n', a)) != std::string::npos) { unsetenv(drop.substr(a, b - a).c_str()); a = b + 1; }
}

// Peak / current resident set, from /proc/self/status.
void rss_kb(long* hwm, long* rss) {
    *hwm = *rss = -1;
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "VmHWM:", 6)) *hwm = atol(line + 6);
        else if (!strncmp(line, "VmRSS:", 6)) *rss = atol(line + 6);
    }
    fclose(f);
}

void* rss_thread(void*) {
    for (;;) {
        sleep(10);
        long hwm, rss;
        rss_kb(&hwm, &rss);
        fprintf(stderr, "[mem] VmHWM %ld MB, VmRSS %ld MB\n", hwm / 1024, rss / 1024);
        LOGI("[mem] VmHWM %ld MB, VmRSS %ld MB", hwm / 1024, rss / 1024);
    }
    return nullptr;
}

#ifdef DES_PGO_GEN
// An instrumented build (android/build_so.sh DES_PGO_GEN=1): the app is never ended the clean way, so the
// profile is written to files/pgo/des.profraw every 20 s (the whole profile so far each time).
extern "C" { void __llvm_profile_set_filename(const char*); int __llvm_profile_write_file(void); }
void* pgo_thread(void*) {
    for (unsigned n = 1;; n++) {
        sleep(20);
        const int r = __llvm_profile_write_file();
        if (r || n <= 2 || n % 15 == 0) fprintf(stderr, "[android] pgo: profile written (%u)%s\n", n, r ? " -- FAILED" : "");
    }
    return nullptr;
}
#endif

// DES_PIN (des.ini; unset = default_pins): "name=mask;name=mask;..." -- every 2 s, each thread whose
// name contains <name> is kept on the cores of the hex <mask> (bit n = core n); "mask:nice" also gives it that nice
// value. MAIN stands for the game's
// main thread (the first "Thread-3": the boot harness's guest thread has only its Java-given name).
// For finding a placement on a phone: the game's main, character and graphics threads hand a frame to
// one another and each is busy about half the time, which the scheduler spreads over the mid cores at
// a middling clock. Example for a Pixel 10 Pro XL (core 7 the prime core, 5-6 mid):
//   DES_PIN=MAIN=80;ChrInsManTh=80;ChrProxyThr=80;HighGraphic=40;Thread-2=20
void pin_threads(const char* spec) {
    DIR* d = opendir("/proc/self/task");
    if (!d) return;
    bool main_seen = false;
    static int said = 0;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        const int tid = atoi(e->d_name);
        char path[64], comm[32] = "";
        snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
        FILE* f = fopen(path, "r");
        if (!f) continue;
        if (!fgets(comm, sizeof comm, f)) comm[0] = 0;
        fclose(f);
        comm[strcspn(comm, "\n")] = 0;
        const bool is_main = !main_seen && !strcmp(comm, "Thread-3");
        if (is_main) main_seen = true;
        for (const char* q = spec; q && *q;) {
            const char* eq = strchr(q, '=');
            if (!eq) break;
            const std::string name(q, eq - q);
            char* rest = nullptr;
            const unsigned long mask = strtoul(eq + 1, &rest, 16);
            const bool hit = name == "MAIN" ? is_main : (strstr(comm, name.c_str()) != nullptr && !(is_main && name == "Thread-3"));
            if (hit && mask) {
                cpu_set_t set;
                CPU_ZERO(&set);
                for (int c = 0; c < 32; c++) if (mask & (1ul << c)) CPU_SET(c, &set);
                const int rc = sched_setaffinity(tid, sizeof set, &set);
                if (rest && *rest == ':') {
                    const int nice = atoi(rest + 1);
                    errno = 0;
                    if (getpriority(PRIO_PROCESS, (id_t)tid) != nice || errno) setpriority(PRIO_PROCESS, (id_t)tid, nice);
                }
                if (said < 24) { said++; fprintf(stderr, "[android] pin %s (tid %d) -> cores %lx%s\n", comm, tid, mask, rc ? " FAILED" : ""); }
                break;
            }
            q = strchr(eq, ';');
            if (q) q++;
        }
    }
    closedir(d);
}

// The placement for a phone of four slow and four fast cores (Exynos 9611: A53 + A73, capacity 369 / 874), used when
// DES_PIN is not set: the threads that hand the frame to one another stay on the fast cores, the sound mixers and the
// file streaming on the slow ones. All had one priority, and the frame's own chain -- HighGraphic, the SPU command
// dispatcher, the drawing thread -- waited for a core up to a fifth of the time while others used it. synth2 is not among them: a voice block has a deadline a slow core would miss.
// The SPU jobs may run anywhere. Each of the four threads of the frame has a fast core of its own (game logic 7, render
// thread 6, drawing 5, dispatcher 4): on a shared mask the scheduler put two of them on one core while another core was idle.
// Measured on the Galaxy A51, heavy level, 360p: 36.7 -> 45.9 fps (one run each). DES_PIN=off = none.
// The physics thread has no core of its own: the game logic sleeps while it steps (31 of 75 ms in Boletaria), so it shares that
// one, or takes the drawing thread's. ChrInsMan hands work to ChrProxy 1,500 times a second without waiting for it: on one
// core each handover put it off the core, and the game logic waits for ChrInsMan at the end of the frame.
// It loses 10 ms a frame to the game thread on that core, yet given cores 4, 6 and 7 the game waited for it as long and
// the fps fell (32.0 -> 25.1, one run each).
const char* default_pins() {
    long cap[8];
    for (int c = 0; c < 9; c++) {
        char p[80];
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpu_capacity", c);
        FILE* f = fopen(p, "r");
        if (c == 8) { if (f) fclose(f); return f ? nullptr : cap[4] >= cap[0] * 3 / 2 && cap[0] == cap[3] && cap[4] == cap[7]
            ? "MAIN=80:-14;Havok=a0:-14;ChrProxy=60:-12;ChrIns=80:-12;HighGraphic=40:-14;FXHG=40:-8;Thread-2=20:-14;vk record=d0:-12;vk submit=f:-10;spu dispatch=10:-14;_synth2=f0:-6;"
              "mali-cmar=3f:-12;vk submit=30:-12;"
              "cellAudio mix=0f;_cellsurMix=0f;_sys_Mixer=0f;MOMixer=0f;MOStream=0f;AudioTrack=0f" : nullptr; }
        if (!f) return nullptr;
        const int ok = fscanf(f, "%ld", &cap[c]);
        fclose(f);
        if (ok != 1 || cap[c] <= 0) return nullptr;
    }
    return nullptr;
}

// The clock keeper (DES_KEEP_CLOCK=1, or a hex mask of cores). schedutil sets the clock of the four fast cores by the busiest
// of them, and a frame here is a chain of threads that wait for one another: each core looks half busy, and on the Galaxy
// A51 they ran at 1.7 of 2.3 GHz while the frame waited for them. This thread is always "running" on the last fast core,
// so the clock stays up; it stands in WFE, where the core's clock is stopped until the timer's event 10,000 times a
// second, and it is SCHED_IDLE, so any thread of the game takes the core from it at once.
void* clock_keeper(void* arg) {
    const unsigned mask = (unsigned)(uintptr_t)arg;
    prctl(PR_SET_NAME, "clock keeper");
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int c = 0; c < 32; c++) if (mask >> c & 1u) CPU_SET(c, &set);
    const int ra = sched_setaffinity(0, sizeof set, &set);
    sched_param sp = {};
    const int rs = sched_setscheduler(0, SCHED_IDLE, &sp);
    fprintf(stderr, "[android] clock keeper on cores %x: affinity %d, idle class %d\n", mask, ra, rs);
    if (ra || rs) return nullptr;
    for (;;) {
        if (vk_android_in_background()) { usleep(300000); continue; }
#if defined(__aarch64__)
        for (int i = 0; i < 2000; i++) __asm__ volatile("wfe");
#else
        return nullptr;
#endif
    }
}

void start_clock_keeper() {
    const char* e = getenv("DES_KEEP_CLOCK");
    const unsigned v = e ? (unsigned)strtoul(e, nullptr, 16) : 0u;
    if (!v) return;
    const unsigned mask = v == 1u ? 0x80u : v;
    pthread_t t;
    if (!pthread_create(&t, nullptr, clock_keeper, (void*)(uintptr_t)mask)) pthread_detach(t);
}

void* pin_thread(void*) {
    const char* spec = getenv("DES_PIN");
    if (!spec) {
        spec = default_pins();
        if (spec) fprintf(stderr, "[android] four slow and four fast cores: %s\n", spec);
    }
    if (!spec || !strchr(spec, '=')) return nullptr;
    const char* const other = getenv("DES_PIN_B");   /* DES_AB=pins: this one against it */
    /* DES_PIN_LIVE=<file>: "name=mask:nice;..." is read from there again every second and goes before the usual pins (the
     * first one that fits a thread counts), so that several placements can be compared within one run. */
    const char* const live = getenv("DES_PIN_LIVE");
    static char both[2048];
    for (;;) {
        const char* now = other && ps3_ab(PS3_AB_PINS) ? other : spec;
        if (live) {
            char more[1024] = "";
            if (FILE* f = fopen(live, "r")) { if (!fgets(more, sizeof more, f)) more[0] = 0; fclose(f); more[strcspn(more, "\r\n")] = 0; }
            snprintf(both, sizeof both, "%s%s%s", more, *more ? ";" : "", spec);
            now = both;
        }
        pin_threads(now);
        sleep(other || live ? 1 : 2);
    }
    return nullptr;
}

// Performance hints (ADPF, android/performance_hint.h, API 33; looked up at run time because the APK's
// minimum is 29). The game's work is spread over a dozen threads that are each busy about half of a
// frame, and for that load the phone's governor keeps the cores well below their top frequency (Pixel 10
// Pro XL: 1.2-2.6 GHz seen on cores that reach 3.05 and 3.78) while frames come late. A hint session
// over all of the process's threads says how long a frame took against how long it may take, and the
// system raises or lowers the clocks from that -- both ways, so a frame rate that is held costs no more
// than it needs. Every 100 ms: the mean frame time since the last report; every 5 s the thread list is
// read again (the game makes threads as it goes) and the session made anew when it changed.
// DES_PERF_HINT=0 (des.ini) turns it off; the target is one frame of DES_FPS.
void* hint_thread(void*) {
    const char* off = getenv("DES_PERF_HINT");
    if (off && *off == '0') return nullptr;
    void* lib = dlopen("libandroid.so", RTLD_NOW);
    if (!lib) return nullptr;
    typedef void* (*get_manager_t)();
    typedef void* (*create_t)(void*, const int32_t*, size_t, int64_t);
    typedef int (*report_t)(void*, int64_t);
    typedef void (*close_t)(void*);
    const auto get_manager = (get_manager_t)dlsym(lib, "APerformanceHint_getManager");
    const auto create = (create_t)dlsym(lib, "APerformanceHint_createSession");
    const auto report = (report_t)dlsym(lib, "APerformanceHint_reportActualWorkDuration");
    const auto close_session = (close_t)dlsym(lib, "APerformanceHint_closeSession");
    void* mgr = (get_manager && create && report && close_session) ? get_manager() : nullptr;
    if (!mgr) { fprintf(stderr, "[android] performance hints: not on this system\n"); return nullptr; }
    const char* fps = getenv("DES_FPS");
    int hz = fps ? atoi(fps) : 30;
    if (fps && !strcmp(fps, "unlimited")) hz = 120;
    if (hz < 20 || hz > 240) hz = 30;
    const int64_t target_ns = 1000000000ll / hz;
    void* session = nullptr;
    size_t n_threads = 0;
    unsigned frames0 = ppu_boot_frames_presented(), ticks = 0;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        if (ticks++ % 50 == 0) {
            int32_t tids[512];
            size_t n = 0;
            if (DIR* d = opendir("/proc/self/task")) {
                while (dirent* e = readdir(d))
                    if (e->d_name[0] != '.' && n < 512) tids[n++] = atoi(e->d_name);
                closedir(d);
            }
            if (n && n != n_threads) {
                if (session) close_session(session);
                session = create(mgr, tids, n, target_ns);
                fprintf(stderr, "[android] performance hints: %s, %zu threads, target %.1f ms\n",
                        session ? "session" : "no session", n, target_ns / 1e6);
                n_threads = session ? n : 0;
            }
        }
        usleep(100000);
        const unsigned frames = ppu_boot_frames_presented();
        struct timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        const int64_t dt = (t.tv_sec - t0.tv_sec) * 1000000000ll + (t.tv_nsec - t0.tv_nsec);
        if (session && frames != frames0 && dt > 0) report(session, dt / (int64_t)(frames - frames0));
        frames0 = frames;
        t0 = t;
    }
    return nullptr;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int SDL_main(int, char**) {
    const char* ext = SDL_AndroidGetExternalStoragePath();
    if (!ext) { LOGE("no external files folder: %s", SDL_GetError()); return 1; }
    const std::string F = ext;
    umask(0);   // what the game creates from here on is open to adb as well (open_up)
    if (chdir(F.c_str()) != 0) { LOGE("chdir %s: %s", F.c_str(), strerror(errno)); return 1; }

    // The logs first, unbuffered, so a crash loses nothing (play.sh's > last_run_*.txt).
    const std::string logs = F + "/logs";
    mkdirs(logs);
    open_up(logs);
    for (const char* n : {"out", "err"}) {
        const std::string cur = logs + "/last_run_" + n + ".txt";
        if (exists(cur)) rename(cur.c_str(), (logs + "/last_run_" + n + "_prev.txt").c_str());
    }
    if (!freopen((logs + "/last_run_out.txt").c_str(), "w", stdout)) LOGE("stdout log: %s", strerror(errno));
    if (!freopen((logs + "/last_run_err.txt").c_str(), "w", stderr)) LOGE("stderr log: %s", strerror(errno));
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    // The storage layer gives new files 0660 whatever the umask: open the logs to adb (shell) by hand.
    chmod((logs + "/last_run_out.txt").c_str(), 0666);
    chmod((logs + "/last_run_err.txt").c_str(), 0666);
    LOGI("files: %s; game log: %s/last_run_err.txt", F.c_str(), logs.c_str());

    // The launcher screen's choices (LauncherActivity writes launcher.ini), then des.ini, which wins: a
    // hand-made or test des.ini still decides everything it names.
    apply_ini(F + "/launcher.ini");
    apply_ini(F + "/des.ini");
#ifdef DES_PGO_GEN
    mkdirs((F + "/pgo").c_str());
    __llvm_profile_set_filename((F + "/pgo/des.profraw").c_str());
    fprintf(stderr, "[android] pgo: an instrumented build, recording to %s/pgo/des.profraw (slow: not for playing)\n", F.c_str());
    { pthread_t t; if (pthread_create(&t, nullptr, pgo_thread, nullptr) == 0) pthread_detach(t); }
#endif

    // The game files: the app's own folder (adb push), else the ones termux_build.sh made on the device (the
    // shell APK, with "All files access").
    std::string G = F + "/game";
    if (const char* d = getenv("DES_GAME_DIR"); d && exists(std::string(d) + "/PS3_GAME/USRDIR/EBOOT.elf")) G = d;   // DeSActivity: may be an SD card
    if (!exists(G + "/PS3_GAME/USRDIR/EBOOT.elf"))
        if (FILE* f = fopen("/sdcard/DemonsSoulsRecomp/game/PS3_GAME/USRDIR/EBOOT.elf", "rb")) {   // not stat: that
            fclose(f);                                                  // succeeds without the access too
            G = "/sdcard/DemonsSoulsRecomp/game";
        }
    fprintf(stderr, "[android] game files: %s\n", G.c_str());
    const std::string eboot = G + "/PS3_GAME/USRDIR/EBOOT.elf";
    if (!exists(eboot)) {
        fprintf(stderr, "no %s: adb push your game/ folder (from SETUP.bat) there first\n", eboot.c_str());
        LOGE("no %s", eboot.c_str());
        return 1;
    }

    // The drives (play.sh: PS3_HDD0_ROOT / PS3_HDD1_ROOT / PS3_DEV_FLASH) and the saves (PS3_GAMEDATA_ROOT;
    // the desktop builds use ./gamedata, which is the same folder here).
    def("PS3_HDD0_ROOT", (F + "/hdd0").c_str());
    // The two caches live in the app's own folder, not beside the game: that one may be an SD card, and on the shared
    // storage an open went through two more file systems (88-317 ms at the worst while a level streamed in).
    const char* own = SDL_AndroidGetInternalStoragePath();
    const std::string C = own && *own ? own : F;
    def("PS3_HDD1_ROOT", (C + "/hdd1").c_str());
    if (C != F && exists(F + "/hdd1/cache")) rm_rf(F + "/hdd1/cache");      // emptied at every start anyway
    def("PS3_DEV_FLASH", (F + "/no_flash").c_str());
    // DES_BOSS_RUSH=1 (the launcher's "Boss rush"): the 30 files boss rush changes are served from
    // files/game_bossrush over files/game (PS3_GAME_OVERLAY, sys_fs.c; android/push_game.sh bossrush puts them
    // there), its own saves in files/bossrush/gamedata -- the normal saves are never used -- and the run
    // timer's files in files/bossrush, as play.sh does with game_bossrush/ and bossrush/.
    if (const char* br = getenv("DES_BOSS_RUSH"); br && *br == '1') {
        if (exists(F + "/game_bossrush/PS3_GAME/USRDIR/PARAM/GAMEPARAM/gameparamna.parambnd.dcx") &&
            exists(F + "/bossrush/timer_font.bin")) {
            def("PS3_GAME_OVERLAY", (F + "/game_bossrush").c_str());
            def("PS3_GAME_OVERLAY_FROM", G.c_str());
            def("DES_BOSS_RUSH_DIR", (F + "/bossrush").c_str());
            def("PS3_GAMEDATA_ROOT", (F + "/bossrush/gamedata").c_str());
            setenv("PS3_TITLE", "Demon's Souls (ps3recomp) - Boss rush", 1);
            fprintf(stderr, "[android] boss rush: files from %s/game_bossrush, saves in %s\n", F.c_str(), getenv("PS3_GAMEDATA_ROOT"));
        } else {
            fprintf(stderr, "[android] boss rush asked for, but files/game_bossrush or files/bossrush/timer_font.bin "
                            "is not there (android/push_game.sh bossrush): the normal game starts\n");
            unsetenv("DES_BOSS_RUSH");
        }
    }
    def("PS3_GAMEDATA_ROOT", (F + "/gamedata").c_str());
    // The HDD1 cache goes before every run, as in play.sh (a killed run leaves truncated files there).
    for (const char* k : {"PS3_HDD0_ROOT", "PS3_HDD1_ROOT", "PS3_DEV_FLASH", "PS3_GAMEDATA_ROOT"}) {
        const char* d = getenv(k);
        if (!d || *d == '\x01') continue;
        if (!strcmp(k, "PS3_HDD1_ROOT")) rm_rf(std::string(d) + "/cache");
        mkdirs(d);
        open_up(d);
    }

    def("PS3_TITLE", "Demon's Souls (ps3recomp)");
    def("GCM_NO_TITLE_RECYCLE", "1");
    def("PS3_NP_STRICT_OFFLINE", "1");
    def("SPU_INTERP_UNLIFTED", "1");
    def("SPURS_JC_EVENTS", "0");
    def("PAD_KEYMAP", "souls");
    def("OSK_TEXT", "Slayer");
    def("PS3_PRIO_START", "1");
    if (exists(F + "/input.toml")) def("PS3_INPUT_MAP", (F + "/input.toml").c_str());
    // The Vulkan renderer: guest programs, batched draws, a full-screen window.
    def("PS3RECOMP_VK_GUEST_PROGRAMS", "1");
    def("PS3RECOMP_VK_WINDOW", "1");
    def("VK_DRAW_BATCH", "1");
    def("PS3RECOMP_VK_FULLSCREEN", "1");
    def("RSX_VK_ASYNC_SHADERS", "1");
    if (C != F && !exists(C + "/cache/spirv") && exists(F + "/cache/spirv")) {      // once: what is compiled already moves over
        mkdirs((C + "/cache/spirv.new").c_str());
        if (copy_files(F + "/cache/spirv", C + "/cache/spirv.new") &&
            rename((C + "/cache/spirv.new").c_str(), (C + "/cache/spirv").c_str()) == 0) {
            rm_rf(F + "/cache/spirv");
            fprintf(stderr, "[android] the shader cache is now in %s\n", C.c_str());
        }
    }
    def("PS3RECOMP_SPIRV_CACHE", (C + "/cache/spirv").c_str());
    // The SPU command dispatcher (NOTES fixes 145, 150).
    def("DES_DISPQ_BATCH", "1");
    def("SPU_DISPQ_WAIT", "1");
    // It sleeps about 14 times a frame, and turned 200 us on a fast core before each sleep.
    def("SPU_DISPQ_SPIN_US", "30");
    // The cheap report lines (play.sh).
    def("AUDIO_RATE", "1");
    def("DES_STEP_STATS", "1");
    def("EVT_BACKLOG", "1");
    def("HITCH_MS", "100");
    // The newest finished picture at each refresh. With FIFO a frame of 28 ms was always shown for two whole refreshes
    // of 16.6 ms, 30.2 fps however much faster it got.
    def("PS3RECOMP_VK_PRESENT_MODE", "mailbox");
    // No movies (no FFmpeg in this build), the console's 30 fps, straight to the title screen.
    def("PS3_NO_SAIL", "1");
    def("DES_FPS", "30");
    def("DES_SKIP_INTRO", "1");
    def("PS3_VERBOSE", "0");
    def("DES_SCREEN_FOV", "horplus");     // DES_SCREEN=window: a wide picture shows more at the sides, nothing cut off above
    clear_unset_markers();
    des_screen_init();
    // DES_FPS: 30 (the console's), 60 (the 60 fps patch), unlimited, or a whole number 31-240 -- as PLAY.bat's
    // custom rate: vblanks at twice the rate, the game's clock scaled to match (at most
    // 200 %), DES_MAX_FPS above 60. For 60 and a custom rate the window also tells Android its frame rate
    // (DES_ANDROID_FRAME_RATE, rsx_vulkan_backend.c), so 40 fps gets a 120 Hz panel.
    if (const char* fps = getenv("DES_FPS")) {
        if (!strcmp(fps, "60")) {
            // The loop waits this many ticks from the end of the last frame's work: 4 of 480 Hz are the 8.3 ms of one
            // tick at 120 Hz, without the wait for the next whole tick. (8 of them cost the Galaxy A51 4 fps.)
            def("DES_60FPS", "1"); def("PS3_VBLANK_HZ", "480"); def("DES_FRAME_INTERVAL", "4"); def("PS3_CLOCK_SCALE", "200");
            def("DES_ANDROID_FRAME_RATE", "60");
        } else if (!strcmp(fps, "unlimited")) {
            def("DES_60FPS", "1"); def("PS3_VBLANK_HZ", "480"); def("PS3_CLOCK_SCALE", "200"); def("DES_MAX_FPS", "240");
        } else if (strcmp(fps, "30") != 0) {
            const int n = atoi(fps);
            if (n >= 31 && n <= 240) {
                char v[16];
                def("DES_60FPS", "1");
                snprintf(v, sizeof v, "%d", n * 2); def("PS3_VBLANK_HZ", v);
                const int cs = (n * 100 + 15) / 30;
                snprintf(v, sizeof v, "%d", cs > 200 ? 200 : cs); def("PS3_CLOCK_SCALE", v);
                if (n > 60) { snprintf(v, sizeof v, "%d", n); def("DES_MAX_FPS", v); }
                snprintf(v, sizeof v, "%d", n); def("DES_ANDROID_FRAME_RATE", v);
            } else {
                fprintf(stderr, "[android] DES_FPS=%s: use 30, 60, unlimited or a whole number 31-240; 30 it is\n", fps);
            }
        }
    }
    // 30 fps on a phone that does not always make it. The console's loop waits for whole 60 Hz ticks, answers a late
    // frame with one without its 3D scene, and moves the game 1/30 s a frame whatever the frame took: the Galaxy A51
    // showed 7 pictures a second at half game speed. Instead: ticks at 240 Hz, 8 to a frame (still at most 30 fps, a
    // late frame waits 4 ms, not 17), every frame drawn, and a step as long as the frame, down to 12 fps.
    // DES_VARIABLE_STEP=0: as on the console.
    { const char* f = getenv("DES_FPS"); const char* v = getenv("DES_VARIABLE_STEP");
      if (f && !strcmp(f, "30") && !(v && *v == '0')) {
          def("DES_60FPS", "1"); def("DES_MAX_FPS", "30"); def("PS3_VBLANK_HZ", "240"); def("DES_FRAME_INTERVAL", "8");
      }
      if (!(v && *v == '0')) { def("DES_MIN_FPS", "12"); def("DES_FRAME_SKIP", "0"); } }
    if (getenv("PS3RECOMP_SPIRV_CACHE")) mkdirs(getenv("PS3RECOMP_SPIRV_CACHE"));
    // Landscape only. The backend's window is resizable, and SDL then asks Android for any orientation
    // (SCREEN_ORIENTATION_FULL_USER), which overrides the manifest's sensorLandscape: the Pixel showed the
    // title screen in portrait.
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");

    fprintf(stderr, "[android] files %s, DES_FPS=%s\n", F.c_str(), getenv("DES_FPS") ? getenv("DES_FPS") : "30");
    pthread_t th;
    if (pthread_create(&th, nullptr, rss_thread, nullptr) == 0) pthread_detach(th);
    if (pthread_create(&th, nullptr, hint_thread, nullptr) == 0) pthread_detach(th);
    if (pthread_create(&th, nullptr, pin_thread, nullptr) == 0) pthread_detach(th);
    start_clock_keeper();

    char arg0[] = "DemonsSoulsRecomp";
    std::string a1 = eboot;
    char* argv[] = {arg0, a1.data(), nullptr};
    const int rc = ds_boot_main(2, argv);

    long hwm, rss;
    rss_kb(&hwm, &rss);
    fprintf(stderr, "[mem] at exit: VmHWM %ld MB, VmRSS %ld MB\n", hwm / 1024, rss / 1024);
    LOGI("game exited with %d (VmHWM %ld MB)", rc, hwm / 1024);
    return rc;
}
