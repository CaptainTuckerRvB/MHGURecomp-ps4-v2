// Autonomous PS5 watchdog & telemetry thread for MHGURecomp.
// Adapted from Cloudiny/orb-ps5-recomp/ps5/orbitals_watchdog_ps5.c & ps5-console test-hooks pattern.
//   - /data/mhgu/exit.flag -> requests graceful rt_exit (flushes pipeline cache + saves), with 5s fallback _exit(0)
//   - /data/mhgu/snap.flag -> triggers built-in async PNG screenshot to /data/mhgu/shots/ps5_snap.png
//   - Every 10s -> logs FPS + free DMEM + free FMEM + direct-memory heap peak/fallbacks to klog
#include <ps5platform/heap.h>
#include <ps5platform/kernel.h>

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

extern int sceKernelUsleep(unsigned us);
extern uint64_t plat_now_ns(void);
extern void ui_request_action(bool restart);
extern volatile uint64_t g_present_count;
extern char g_shot_request[256];

static atomic_int g_wd_started = 0;

static void *watchdog_main(void *arg) {
    (void)arg;
    int64_t dmem_total = sceKernelGetDirectMemorySize();
    if (dmem_total <= 0) dmem_total = (int64_t)(12ULL << 30);

    uint64_t prev_ns = plat_now_ns();
    uint64_t prev_frames = g_present_count;
    uint64_t exit_req_ns = 0;
    int snap_seq = 0;

    for (;;) {
        uint64_t now = plat_now_ns();

        // 1. Clean remote shutdown via /data/mhgu/exit.flag
        if (!exit_req_ns && access("/data/mhgu/exit.flag", F_OK) == 0) {
            unlink("/data/mhgu/exit.flag");
            fprintf(stderr, "[mhgu-ps5] exit.flag detected — requesting graceful shutdown\n");
            fflush(stderr);
            ui_request_action(false);
            exit_req_ns = now;
        }
        if (exit_req_ns && now >= exit_req_ns + 5000000000ULL) {
            fprintf(stderr, "[mhgu-ps5] graceful exit timed out after 5s — forcing _exit(0)\n");
            fflush(stderr);
            _exit(0);
        }

        // 2. Remote live framebuffer screenshot via /data/mhgu/snap.flag
        if (access("/data/mhgu/snap.flag", F_OK) == 0) {
            unlink("/data/mhgu/snap.flag");
            snprintf(g_shot_request, 256, "shots/ps5_snap_%03d.png", snap_seq++);
            fprintf(stderr, "[mhgu-ps5] snap.flag -> requested %s\n", g_shot_request);
        }

        // 3. Periodic 10s FPS + DMEM + FMEM + dlmalloc heap telemetry
        if (now >= prev_ns + 10000000000ULL) {
            uint64_t cur_frames = g_present_count;
            double dt = (double)(now - prev_ns) / 1e9;
            double fps = dt > 0.0 ? (double)(cur_frames - prev_frames) / dt : 0.0;
            prev_ns = now;
            prev_frames = cur_frames;

            int64_t dmem_off = 0;
            size_t dmem_avail = 0, fmem_avail = 0;
            (void)sceKernelAvailableDirectMemorySize(0, dmem_total, 0x10000u, &dmem_off, &dmem_avail);
            (void)sceKernelAvailableFlexibleMemorySize(&fmem_avail);

            struct ps5_heap_stats hs;
            memset(&hs, 0, sizeof hs);
            ps5_heap_stats(&hs);

            fprintf(stderr,
                    "[mhgu-ps5] telemetry: frames=%llu fps=%.1f dmem_largest=%zuMiB fmem_free=%zuMiB "
                    "heap_mapped=%zuMiB heap_peak=%zuMiB libc_fb=%llu\n",
                    (unsigned long long)cur_frames, fps,
                    dmem_avail >> 20, fmem_avail >> 20,
                    hs.mapped_bytes >> 20, hs.peak_bytes >> 20,
                    hs.libc_fallbacks);
        }

        (void)sceKernelUsleep(100000u); // 100 ms
    }
    return NULL;
}

void mhgu_ps5_watchdog_start(void) {
    int expected = 0;
    if (!atomic_compare_exchange_strong(&g_wd_started, &expected, 1)) return;
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &attr, watchdog_main, NULL) != 0) {
        atomic_store(&g_wd_started, 0);
    }
    pthread_attr_destroy(&attr);
}
