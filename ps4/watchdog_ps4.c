#define _POSIX_C_SOURCE 200809L

#include <ps4_kit.h>
#include <ps4_kit_diag.h>

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

PS4_DIAG_DATA_DIR("/data/mhgu");

static atomic_int watchdog_started;

static void ensure_directory(const char *path)
{
    struct stat status;
    if (mkdir(path, 0777) != 0 && errno != EEXIST) {
        ps4_boot_tracef("watchdog: mkdir %s failed: %d", path, errno);
        return;
    }
    if (stat(path, &status) != 0 || !S_ISDIR(status.st_mode)) {
        ps4_boot_tracef("watchdog: %s is not a directory", path);
    }
}

static void *watchdog_main(void *unused)
{
    (void)unused;
    ps4_watch_thread("MHGU watchdog");
    ensure_directory("/data/mhgu/save");
    ensure_directory("/data/mhgu/cache");
    ensure_directory("/data/mhgu/mods");
    ensure_directory("/data/mhgu/cheats");
    ensure_directory("/data/mhgu/shots");
    ensure_directory("/data/mhgu/mesa-cache");
    ps4_boot_trace("watchdog: started");

    for (;;) {
        if (access("/data/mhgu/exit.flag", F_OK) == 0) {
            if (unlink("/data/mhgu/exit.flag") != 0) {
                ps4_boot_tracef("watchdog: cannot remove exit.flag: %d", errno);
            }
            ps4_boot_trace("watchdog: exit.flag detected; shutting down");
            exit(0);
        }

        char heap[160];
        ps4rt_heap_report(heap, sizeof heap);
        ps4_boot_tracef("watchdog: alive; %s", heap);

        struct timespec delay = { .tv_sec = 10, .tv_nsec = 0 };
        while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {
        }
    }
}

void mhgu_ps4_watchdog_start(void)
{
    int expected = 0;
    if (!atomic_compare_exchange_strong(&watchdog_started, &expected, 1)) {
        return;
    }

    pthread_t thread;
    pthread_attr_t attributes;
    int error = pthread_attr_init(&attributes);
    if (error != 0) {
        atomic_store(&watchdog_started, 0);
        ps4_boot_tracef("watchdog: cannot initialize thread attributes: %d", error);
        return;
    }
    error = pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    if (error == 0) {
        error = pthread_create(&thread, &attributes, watchdog_main, NULL);
    }
    int destroy_error = pthread_attr_destroy(&attributes);
    if (error != 0) {
        atomic_store(&watchdog_started, 0);
        ps4_boot_tracef("watchdog: cannot start thread: %d", error);
    }
    if (destroy_error != 0) {
        ps4_boot_tracef("watchdog: pthread_attr_destroy failed: %d", destroy_error);
    }
}
