// PS5 host platform layer for MHGURecomp (runtime/platform.h).
// Adapted from la-ps5/ps5/platform/guest_memory.c & process.c (MIT).
#include "platform.h"
#include "native_platform.h"

#include <SDL3/SDL.h>
#include <ps5platform/context.h>
#include <ps5platform/fp.h>
#include <ps5platform/klog.h>
#include <ps5platform/libc.h>
#include <ps5platform/shm.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int sceSystemServiceHideSplashScreen(void);
int sceSystemServiceLoadExec(const char *path, const char *const *argv);
int sceKernelUsleep(unsigned us);
int sceVideoOutOpen(int32_t user, int32_t bus, int32_t index, const void *param);
int sceVideoOutClose(int32_t handle);
int sceVideoOutGetResolutionStatus(int32_t handle, void *status);
void mhgu_ps4_watchdog_start(void);

void catchReturnFromMain(int status);
static void log_and_exit(const char *who, int status, void *caller) {
    fprintf(stderr, "[mhgu-ps5] %s(%d) called from %p (base=%p off=0x%llx)\n",
            who, status, caller, (void *)&log_and_exit,
            (unsigned long long)((uintptr_t)caller - (uintptr_t)&log_and_exit));
    fflush(stderr);
    sceKernelUsleep(250000);
    catchReturnFromMain(status);
}
void __wrap_exit(int status) { log_and_exit("exit", status, __builtin_return_address(0)); }
void __wrap__Exit(int status) { log_and_exit("_Exit", status, __builtin_return_address(0)); }
void __wrap__exit(int status) { log_and_exit("_exit", status, __builtin_return_address(0)); }
void __wrap_abort(void) { log_and_exit("abort", 1, __builtin_return_address(0)); }

void (*plat_touch_hook)(uint64_t guest_addr, int write) = NULL;

// ---- guest address space (direct memory via libps5platform, zero flexible pool cost)
static uint64_t g_guest_lo = 0, g_guest_hi = 0;
#define DIRECT_UNIT 0x10000ull
#define MAX_SHM_UNITS_PER_ALLOC 1024ull /* 64 MiB max contiguous direct-memory slice */
#define MAX_SHM_CHUNKS 65536 /* 4 GiB / 64 KiB */

static uint8_t g_chunk_committed[MAX_SHM_CHUNKS];
static pthread_mutex_t g_mem_lock = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    int32_t full_width;
    int32_t full_height;
    int32_t pane_width;
    int32_t pane_height;
    uint64_t refresh_rate;
    float screen_size_in_inch;
    uint16_t flags;
    uint16_t reserved0;
    uint32_t reserved1[3];
    uint32_t pad[16];
} Ps5VideoOutResolutionStatus;

static void detect_ps5_output_resolution(void) {
    if (getenv("SDL_PS5_DISPLAY") && getenv("MHGU_PS5_DISPLAY")) return;
    int vh = sceVideoOutOpen(0xFF, 0, 0, NULL);
    if (vh < 0) {
        fprintf(stderr, "[mhgu-ps5] sceVideoOutOpen failed (%08x), defaulting to 1920x1080\n", (unsigned)vh);
        return;
    }
    Ps5VideoOutResolutionStatus st;
    memset(&st, 0, sizeof st);
    int rc = sceVideoOutGetResolutionStatus(vh, &st);
    sceVideoOutClose(vh);
    if (rc == 0 && st.full_width >= 1280 && st.full_width <= 3840 &&
        st.full_height >= 720 && st.full_height <= 2160) {
        char buf[32];
        snprintf(buf, sizeof buf, "%dx%d", st.full_width, st.full_height);
        setenv("SDL_PS5_DISPLAY", buf, 0);
        setenv("MHGU_PS5_DISPLAY", buf, 0);
        fprintf(stderr, "[mhgu-ps5] detected PS5 output resolution: %dx%d (pane %dx%d)\n",
                st.full_width, st.full_height, st.pane_width, st.pane_height);
    } else {
        fprintf(stderr, "[mhgu-ps5] sceVideoOutGetResolutionStatus rc=%08x (%dx%d), defaulting to 1920x1080\n",
                (unsigned)rc, st.full_width, st.full_height);
    }
}

static pthread_once_t g_klog_once = PTHREAD_ONCE_INIT;
static void init_klog_once(void) {
    ps5_klog_capture_stderr("[MHGU-PS5] ");
    detect_ps5_output_resolution();
}

static bool guest_contains(uint64_t addr, uint64_t size) {
    return g_guest_hi && addr >= g_guest_lo && addr <= g_guest_hi && size <= g_guest_hi - addr;
}

bool plat_reserve_guest(uint64_t base, uint64_t size) {
    pthread_once(&g_klog_once, init_klog_once);
    if (g_guest_hi || !base || !size || (base % DIRECT_UNIT) || (size % DIRECT_UNIT)) {
        fprintf(stderr, "[mhgu-ps5] plat_reserve_guest bad args: base=%llx size=%llx\n",
                (unsigned long long)base, (unsigned long long)size);
        return false;
    }
    void *got = NULL;
    int rc = ps5_vrange_reserve(size, (void *)(uintptr_t)base, DIRECT_UNIT, &got);
    if (rc != 0 || (uint64_t)(uintptr_t)got != base) {
        fprintf(stderr, "[mhgu-ps5] ps5_vrange_reserve(%llx, %llx) -> got=%p rc=%08x\n",
                (unsigned long long)base, (unsigned long long)size, got, (unsigned)rc);
        return false;
    }
    g_guest_lo = base;
    g_guest_hi = base + size;
    return true;
}

void plat_commit(uint64_t host_addr, uint64_t size) {
    if (!size) return;
    uint64_t lo = host_addr & ~(DIRECT_UNIT - 1ull);
    uint64_t hi = (host_addr + size + DIRECT_UNIT - 1ull) & ~(DIRECT_UNIT - 1ull);
    uint64_t len = hi - lo;
    if (!guest_contains(lo, len)) {
        fprintf(stderr, "[mhgu-ps5] plat_commit OOB %llx+%llx\n",
                (unsigned long long)lo, (unsigned long long)len);
        abort();
    }
    uint64_t idx_start = (lo - g_guest_lo) / DIRECT_UNIT;
    uint64_t idx_end = (hi - g_guest_lo) / DIRECT_UNIT;
    if (idx_end > MAX_SHM_CHUNKS) idx_end = MAX_SHM_CHUNKS;

    pthread_mutex_lock(&g_mem_lock);
    uint64_t i = idx_start;
    while (i < idx_end) {
        while (i < idx_end && g_chunk_committed[i]) i++;
        if (i >= idx_end) break;
        uint64_t run_start = i;
        while (i < idx_end && !g_chunk_committed[i] && (i - run_start) < MAX_SHM_UNITS_PER_ALLOC) i++;
        uint64_t run_addr = g_guest_lo + run_start * DIRECT_UNIT;
        size_t run_len = (size_t)((i - run_start) * DIRECT_UNIT);
        struct ps5_shm shm = {0};
        int rc = ps5_shm_create(run_len, &shm);
        if (rc != 0) {
            pthread_mutex_unlock(&g_mem_lock);
            fprintf(stderr, "[mhgu-ps5] ps5_shm_create(%zx) failed: %08x\n", run_len, (unsigned)rc);
            abort();
        }
        void *view = NULL;
        rc = ps5_shm_map(&shm, 0, run_len, (void *)(uintptr_t)run_addr,
                         PS5_SHM_READ | PS5_SHM_WRITE, PS5_SHM_FIXED, &view);
        if (rc != 0) {
            ps5_shm_destroy(&shm);
            pthread_mutex_unlock(&g_mem_lock);
            fprintf(stderr, "[mhgu-ps5] ps5_shm_map(%llx+%zx) failed: %08x\n",
                    (unsigned long long)run_addr, run_len, (unsigned)rc);
            abort();
        }
        for (uint64_t j = run_start; j < i; j++) g_chunk_committed[j] = 1;
    }
    pthread_mutex_unlock(&g_mem_lock);
}

int plat_protect(uint64_t host_addr, uint64_t size, int prot) {
    if (!guest_contains(host_addr, size) || !size) {
        errno = EINVAL;
        return -1;
    }
    (void)prot; // Direct memory pages stay RW on SDK b83202be; safe for MHGURecomp
    return 0;
}

bool plat_committed(uint64_t addr, uint64_t *end) {
    if (!guest_contains(addr, 1)) {
        if (end) *end = 0;
        return false;
    }
    uint64_t idx = (addr - g_guest_lo) / DIRECT_UNIT;
    pthread_mutex_lock(&g_mem_lock);
    if (!g_chunk_committed[idx]) {
        pthread_mutex_unlock(&g_mem_lock);
        if (end) *end = 0;
        return false;
    }
    uint64_t i = idx + 1;
    while (i < MAX_SHM_CHUNKS && g_chunk_committed[i]) i++;
    pthread_mutex_unlock(&g_mem_lock);
    if (end) *end = g_guest_lo + i * DIRECT_UNIT;
    return true;
}

int plat_written_pages(uint64_t addr, uint64_t size, uint64_t *pages, int max, uint64_t *page) {
    (void)addr; (void)size; (void)pages; (void)max;
    if (page) *page = PLAT_PAGE;
    return -1; // Clean fallback to MHGURecomp's built-in texture-hashing path
}

const char *plat_write_watch_mode(void) { return "none (content hash)"; }
uint64_t plat_write_watch_faults(void) { return 0; }

int64_t plat_pread_guest(int fd, void *dst, uint64_t n, int64_t off) {
    if (!n) return 0;
    if (guest_contains((uint64_t)(uintptr_t)dst, n))
        plat_commit((uint64_t)(uintptr_t)dst, n);
    uint64_t got = 0;
    while (got < n) {
        ssize_t r = pread(fd, (uint8_t *)dst + got, (size_t)(n - got), (off_t)(off + (int64_t)got));
        if (r < 0) {
            if (errno == EINTR) continue;
            return got ? (int64_t)got : -1;
        }
        if (r == 0) break;
        got += (uint64_t)r;
    }
    return (int64_t)got;
}

// ---- time
uint64_t plat_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

void plat_sleep_until_ns(uint64_t t) {
    struct timespec ts = {.tv_sec = (time_t)(t / 1000000000ull), .tv_nsec = (long)(t % 1000000000ull)};
    while (ps5_clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
}

// ---- process
static char g_data_dir[256] = "/data/mhgu";

static void ensure_dir(const char *path) {
    mkdir(path, 0777);
    chmod(path, 0777);
}

static void sync_display_env(void) {
    const char *mhgu_disp = getenv("MHGU_PS5_DISPLAY");
    const char *sdl_disp = getenv("SDL_PS5_DISPLAY");
    if (mhgu_disp && *mhgu_disp && (!sdl_disp || !*sdl_disp)) {
        char norm[64];
        unsigned pw = 0, ph = 0;
        if (sscanf(mhgu_disp, "%ux%u", &pw, &ph) == 2 && pw >= 1280 && ph >= 720) {
            snprintf(norm, sizeof norm, "%ux%u", pw, ph);
        } else if (strstr(mhgu_disp, "2160") || strstr(mhgu_disp, "4k") || strstr(mhgu_disp, "4K")) {
            strcpy(norm, "3840x2160");
        } else if (strstr(mhgu_disp, "1440")) {
            strcpy(norm, "2560x1440");
        } else {
            strcpy(norm, "1920x1080");
        }
        setenv("SDL_PS5_DISPLAY", norm, 1);
        SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "SDL_PS5_DISPLAY", norm, true);
    } else if (sdl_disp && *sdl_disp && (!mhgu_disp || !*mhgu_disp)) {
        setenv("MHGU_PS5_DISPLAY", sdl_disp, 1);
    }
}

void plat_init(void) {
    ps5_fp_ieee();
    pthread_once(&g_klog_once, init_klog_once);
    fprintf(stderr, "[mhgu-ps5] startup (build %s %s)\n", __DATE__, __TIME__);
    sceSystemServiceHideSplashScreen();

    ensure_dir("/data/mhgu");
    struct stat st;
    if (stat("/data/mhgu", &st) != 0 || !S_ISDIR(st.st_mode)) {
        strcpy(g_data_dir, "/app0/user");
        ensure_dir(g_data_dir);
    }
    char sub[320];
    snprintf(sub, sizeof sub, "%s/save", g_data_dir); ensure_dir(sub);
    snprintf(sub, sizeof sub, "%s/cache", g_data_dir); ensure_dir(sub);
    snprintf(sub, sizeof sub, "%s/mods", g_data_dir); ensure_dir(sub);
    snprintf(sub, sizeof sub, "%s/cheats", g_data_dir); ensure_dir(sub);
    snprintf(sub, sizeof sub, "%s/shots", g_data_dir); ensure_dir(sub);
    snprintf(sub, sizeof sub, "%s/mesa-cache", g_data_dir); ensure_dir(sub);
    setenv("MESA_SHADER_CACHE_DIR", sub, 1);
    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "MESA_SHADER_CACHE_DIR", sub, true);
    setenv("MESA_SHADER_CACHE_DISABLE", "false", 0);
    if (chdir(g_data_dir) != 0) {
        fprintf(stderr, "[mhgu-ps5] virtual chdir(%s) failed: %d\n", g_data_dir, errno);
    }
    setenv("MHGU_DATA_DIR", g_data_dir, 0);
    sync_display_env();

    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "SDL_VIDEODRIVER", "ps5", true);
    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "SDL_AUDIODRIVER", "ps5", true);
    mhgu_ps4_watchdog_start();
}

bool plat_exe_path(char *buf, size_t size) {
    const char *p = "/app0/eboot.bin";
    if (!buf || size <= strlen(p)) return false;
    strcpy(buf, p);
    return true;
}

unsigned long plat_process_id(void) { return (unsigned long)getpid(); }
bool plat_wait_process(unsigned long pid) { (void)pid; return true; }
bool plat_lock_file(const char *path) { (void)path; return true; }
void plat_standalone(void) {}

bool plat_user_dir(char *buf, size_t size) {
    if (!buf || size <= strlen(g_data_dir)) return false;
    strcpy(buf, g_data_dir);
    return true;
}

bool plat_list_dir(const char *dir, PlatListFn fn, void *arg) {
    DIR *d = opendir(dir);
    if (!d) return false;
    int dfd = dirfd(d);
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        struct stat st;
        int kind = PLAT_ENT_OTHER;
        uint64_t size = 0;
        int64_t mtime = 0;
        bool got_stat = false;
        if (dfd >= 0 && fstatat(dfd, e->d_name, &st, 0) == 0) {
            got_stat = true;
        } else {
            char full[PATH_MAX];
            if (snprintf(full, sizeof full, "%s/%s", dir, e->d_name) < (int)sizeof full && stat(full, &st) == 0)
                got_stat = true;
        }
        if (got_stat) {
            if (S_ISREG(st.st_mode)) { kind = PLAT_ENT_FILE; size = (uint64_t)st.st_size; }
            else if (S_ISDIR(st.st_mode)) kind = PLAT_ENT_DIR;
            mtime = (int64_t)st.st_mtime;
        }
        fn(e->d_name, kind, size, mtime, arg);
    }
    closedir(d);
    return true;
}

static void count_cb(const char *name, int kind, uint64_t size, int64_t mtime, void *arg) {
    (void)name; (void)size; (void)mtime;
    if (kind == PLAT_ENT_FILE) (*(int *)arg)++;
}

int plat_count_files(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int total = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char full[PATH_MAX];
        if (snprintf(full, sizeof full, "%s/%s", dir, e->d_name) >= (int)sizeof full) continue;
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (S_ISREG(st.st_mode)) total++;
        else if (S_ISDIR(st.st_mode)) total += plat_count_files(full);
    }
    closedir(d);
    (void)count_cb;
    return total;
}

bool plat_use_folder(const char *utf8, char *buf, size_t size) {
    if (!utf8 || !buf || size <= strlen(utf8)) return false;
    ensure_dir(utf8);
    struct stat st;
    if (stat(utf8, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    strcpy(buf, utf8);
    return true;
}

const char *plat_utf8_path(const char *path, char *buf, size_t size) {
    if (!path) return "";
    if (!buf || !size) return path;
    snprintf(buf, size, "%s", path);
    return buf;
}

bool plat_plain_entry(const char *path, bool dir) {
    struct stat st;
    if (lstat(path, &st) != 0) return false;
    return dir ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode);
}

void plat_error_box(const char *msg) {
    fprintf(stderr, "[mhgu-ps5 ERROR] %s\n", msg ? msg : "(null)");
    fflush(stderr);
}

void plat_fatal_notice(void) { fflush(stderr); }
void plat_x11_display(void *display) { (void)display; }

const char *plat_symbol(uint64_t pc, uint64_t *offset) {
    (void)pc;
    if (offset) *offset = 0;
    return NULL;
}

void plat_print_backtrace(void) {
    void *frames[32];
    int n = ps5_backtrace(frames, 32);
    for (int i = 0; i < n; i++) fprintf(stderr, "[mhgu-ps5] frame %d: %p\n", i, frames[i]);
}

static void crash_handler(int sig, siginfo_t *info, void *context) {
    ucontext_t *uc = (ucontext_t *)context;
    uint64_t addr = info ? (uint64_t)(uintptr_t)info->si_addr : 0;
    uint64_t pc = uc ? (uint64_t)uc->uc_mcontext.mc_rip : 0;
    char msg[64];
    snprintf(msg, sizeof msg, "signal %d", sig);
    rt_fault_report(msg, addr, pc, 0);
}

static pthread_once_t g_handler_once = PTHREAD_ONCE_INIT;
static void install_handlers(void) {
    struct sigaction act = {0};
    act.sa_sigaction = crash_handler;
    act.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&act.sa_mask);
    int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE};
    for (unsigned i = 0; i < sizeof sigs / sizeof *sigs; i++)
        sigaction(sigs[i], &act, NULL);
}

void plat_crash_handler_install(void) {
    static __thread bool installed = false;
    if (installed) return;
    stack_t ss = {.ss_sp = malloc(0x10000), .ss_size = 0x10000};
    if (ss.ss_sp) sigaltstack(&ss, NULL);
    pthread_once(&g_handler_once, install_handlers);
    installed = true;
}
