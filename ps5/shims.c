static const char *ps5_data_dir(void) { return "/data/mhgu"; }
/*
 * Ghostship for the PlayStation 5 - libc names no module a title loads exports.
 *
 * The SDK's stubs let these link, but the import is null at run time and its
 * first call jumps to address 0. tools/link-title.sh binds each name to its
 * ps5dl_ answer here (its `shims` list must name every function below).
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>

/* Nothing a title writes to is a terminal: its output goes to klog. */
int
ps5dl_isatty(int fd)
{
   (void)fd;
   errno = ENOTTY;
   return 0;
}

/* One user, and no privilege to drop (SDL asks whether the process is setuid). */
int
ps5dl_getresuid(unsigned *real, unsigned *effective, unsigned *saved)
{
   *real = *effective = *saved = 0;
   return 0;
}

int
ps5dl_getresgid(unsigned *real, unsigned *effective, unsigned *saved)
{
   *real = *effective = *saved = 0;
   return 0;
}

/* No list of loaded modules to walk (Borealis's crash report names the module
 * of each frame with it): it reports addresses, which run-title.py symbolises. */
int
ps5dl_dl_iterate_phdr(int (*callback)(void *, unsigned long, void *), void *data)
{
   (void)callback;
   (void)data;
   return 0;
}

/* Files belong to no one in particular. */
int
ps5dl_fchown(int fd, unsigned owner, unsigned group)
{
   (void)fd;
   (void)owner;
   (void)group;
   return 0;
}

/* A title is one process: nothing can be started from it (SDL's process API,
 * Borealis's "restart" and "open a URL"). */
int
ps5dl_fork(void)
{
   errno = ENOSYS;
   return -1;
}

int
ps5dl_vfork(void)
{
   errno = ENOSYS;
   return -1;
}

int
ps5dl_execlp(const char *file, const char *argument, ...)
{
   (void)file;
   (void)argument;
   errno = ENOSYS;
   return -1;
}

int
ps5dl_setsid(void)
{
   errno = ENOSYS;
   return -1;
}

/* FreeBSD's _PC_NAME_MAX and _PC_PATH_MAX; no other limit is known. */
long
ps5dl_pathconf(const char *path, int name)
{
   (void)path;
   switch (name) {
   case 4:
      return 255;
   case 5:
      return 1024;
   default:
      errno = EINVAL;
      return -1;
   }
}

/* The network is not used: addresses have no names. */
int
ps5dl_getnameinfo(const void *address, unsigned length, char *host, unsigned host_size, char *service,
                  unsigned service_size, int flags)
{
   (void)address;
   (void)length;
   (void)host;
   (void)host_size;
   (void)service;
   (void)service_size;
   (void)flags;
   return 4; /* EAI_FAIL */
}

const char *
ps5dl_gai_strerror(int code)
{
   (void)code;
   return "name resolution is not available";
}

/* lstat does not work for a title (anything but a missing file's ENOENT made
 * std::filesystem::symlink_status report an occupied path, so Aurora refused to
 * create the memory card's save, and SQLite refused to open its databases). A
 * title's folders hold no symbolic links: stat answers the same. */
struct stat;
int stat(const char *path, struct stat *out);

int
ps5dl_lstat(const char *path, struct stat *out)
{
   return stat(path, out);
}

#include "platform.h"

/* No /tmp for a title: a scratch file in its own folder, gone when it is closed. */
#include <stdio.h>
#include <unistd.h>

FILE *
ps5dl_tmpfile(void)
{
   static int serial;
   char path[300];
   snprintf(path, sizeof path, "%s/.tmp-%d", ps5_data_dir(), __atomic_fetch_add(&serial, 1, __ATOMIC_RELAXED));
   FILE *file = fopen(path, "w+");
   if (file)
      unlink(path);
   return file;
}

/* ------------------------------------------------------------------ the clock
 * clock_gettime is a system call on the console (about a microsecond: a sampled
 * render thread spent a fifth of its busy time in it, for the runtime's own
 * profiler, which timestamps every operation and is "cheap enough to stay on"
 * where the clock is read in user space). The monotonic clocks are served here
 * from the CPU's timestamp counter instead: anchored to the kernel's clock,
 * anchored again once a second (so a deadline computed from this clock and
 * handed to the kernel, as a timed wait is, stays within microseconds), with
 * the counter's rate measured between anchors, and never going backwards.
 * Every other clock is the kernel's.
 *
 * This belongs in the platform layer (PS5_PayloadSDK), for every title: it is
 * here until it is there. */
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>

int sceKernelClockGettime(int clock, struct timespec *out);
uint64_t sceKernelGetTscFrequency(void);

#define PS5_CLOCK_MONOTONIC 4
#define PS5_CLOCK_MONOTONIC_PRECISE 11
#define PS5_CLOCK_MONOTONIC_FAST 12

static _Atomic uint32_t clock_sequence;      /* odd while an anchor is being written */
static atomic_flag clock_anchoring = ATOMIC_FLAG_INIT;
static uint64_t clock_anchor_tsc, clock_anchor_ns, clock_anchor_kernel_ns, clock_rate;
static _Atomic uint64_t clock_next_anchor;   /* in counter ticks; 0 before the first */
static _Atomic uint64_t clock_last_ns;

static uint64_t
clock_kernel_ns(void)
{
   struct timespec t;
   sceKernelClockGettime(PS5_CLOCK_MONOTONIC, &t);
   return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void
clock_anchor(void)
{
   if (atomic_flag_test_and_set(&clock_anchoring))
      return; /* another thread is at it */
   const uint64_t kernel = clock_kernel_ns();
   const uint64_t tsc = __builtin_ia32_rdtsc();
   uint64_t rate = clock_rate ? clock_rate : sceKernelGetTscFrequency();
   uint64_t now = kernel;
   if (clock_anchor_tsc) {
      const uint64_t ticks = tsc - clock_anchor_tsc, ns = kernel - clock_anchor_kernel_ns;
      if (ns > 500000000ull) {
         /* the counter's rate as the kernel's clock saw it; a wild value (a counter that
          * differs between cores) is not taken */
         const uint64_t measured = (uint64_t)((unsigned __int128)ticks * 1000000000ull / ns);
         if (measured > rate - rate / 100 && measured < rate + rate / 100)
            rate = measured;
      }
      const uint64_t estimate = clock_anchor_ns + (uint64_t)((unsigned __int128)ticks * 1000000000ull / clock_rate);
      if (estimate > now)
         now = estimate; /* never backwards: the kernel's clock catches up */
   }
   atomic_fetch_add(&clock_sequence, 1);
   clock_anchor_tsc = tsc;
   clock_anchor_ns = now;
   clock_anchor_kernel_ns = kernel;
   clock_rate = rate;
   atomic_fetch_add(&clock_sequence, 1);
   atomic_store(&clock_next_anchor, tsc + rate);
   atomic_flag_clear(&clock_anchoring);
}

int
ps5dl_clock_gettime(int clock, struct timespec *out)
{
   if (clock != PS5_CLOCK_MONOTONIC && clock != PS5_CLOCK_MONOTONIC_PRECISE && clock != PS5_CLOCK_MONOTONIC_FAST)
      return sceKernelClockGettime(clock, out) == 0 ? 0 : -1;
   uint64_t ns;
   for (;;) {
      const uint64_t tsc = __builtin_ia32_rdtsc();
      if (tsc >= atomic_load_explicit(&clock_next_anchor, memory_order_relaxed))
         clock_anchor();
      const uint32_t sequence = atomic_load(&clock_sequence);
      if (sequence & 1)
         continue;
      const uint64_t anchor_tsc = clock_anchor_tsc, anchor_ns = clock_anchor_ns, rate = clock_rate;
      if (atomic_load(&clock_sequence) != sequence || !rate)
         continue;
      const uint64_t ticks = tsc >= anchor_tsc ? tsc - anchor_tsc : 0;
      ns = anchor_ns + (uint64_t)((unsigned __int128)ticks * 1000000000ull / rate);
      break;
   }
   uint64_t last = atomic_load_explicit(&clock_last_ns, memory_order_relaxed);
   while (ns > last && !atomic_compare_exchange_weak(&clock_last_ns, &last, ns)) {
   }
   if (ns < last)
      ns = last;
   out->tv_sec = (time_t)(ns / 1000000000ull);
   out->tv_nsec = (long)(ns % 1000000000ull);
   return 0;
}

/* A title has no working directory: getcwd and realpath are refused (EPERM), and
 * std::filesystem's canonical, absolute and relative are built on them. The
 * title's own folder answers as the working directory, and a path is resolved
 * by its text, since a title's folders hold no symbolic links. */
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define PS5_HOME "/app0"

char *
ps5dl_getcwd(char *buffer, size_t size)
{
   if (!buffer) {
      if (size == 0)
         size = 1024;
      buffer = malloc(size);
      if (!buffer)
         return NULL;
   }
   if (size < sizeof PS5_HOME) {
      errno = ERANGE;
      return NULL;
   }
   memcpy(buffer, PS5_HOME, sizeof PS5_HOME);
   return buffer;
}

char *
ps5dl_realpath(const char *path, char *resolved)
{
   char full[1024], out[1024];
   struct stat status;
   size_t length = 0;

   if (!path || !*path) {
      errno = path ? ENOENT : EINVAL;
      return NULL;
   }
   if ((size_t)snprintf(full, sizeof full, "%s%s", path[0] == '/' ? "" : PS5_HOME "/", path) >= sizeof full) {
      errno = ENAMETOOLONG;
      return NULL;
   }
   /* "." dropped, ".." takes the component before it, slashes once each */
   for (const char *part = full; *part;) {
      size_t size;
      while (*part == '/')
         part++;
      size = strcspn(part, "/");
      if (size == 2 && part[0] == '.' && part[1] == '.') {
         while (length > 0 && out[--length] != '/')
            ;
      } else if (size > 0 && !(size == 1 && part[0] == '.')) {
         out[length++] = '/';
         memcpy(out + length, part, size);
         length += size;
      }
      part += size;
   }
   if (length == 0)
      out[length++] = '/';
   out[length] = 0;
   if (stat(out, &status) != 0) {
      errno = ENOENT;
      return NULL;
   }
   if (!resolved) {
      resolved = malloc(1024);
      if (!resolved)
         return NULL;
   }
   memcpy(resolved, out, length + 1);
   return resolved;
}

/* SDL2_net's SDLNet_ResolveIP (Shipwright's network features): the console's
 * libc exports no gethostbyaddr. A reverse lookup simply finds nothing. */
#include <netdb.h>
struct hostent *
gethostbyaddr(const void *addr, socklen_t len, int type)
{
   (void)addr; (void)len; (void)type;
   return NULL;
}

/* ... and no gethostbyname: SDLNet_ResolveHost still takes numeric addresses
 * (inet_addr); names do not resolve. */
struct hostent *
gethostbyname(const char *name)
{
   (void)name;
   return NULL;
}

/* ---- MHGURecomp Stage 1 / PS5 shims ---- */
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

const char *g_sdl_choice = "bundled-ps5";

#ifdef MHGU_NULL_BACKEND
int g_shadow_scissor_mode = 0;
int g_clear_draw = 0;
int g_gpuprof_request = 0;
void vk_cycle_msaa(void) {}
void vk_set_msaa(int m) { (void)m; }
#endif

size_t wcsnlen(const wchar_t *s, size_t maxlen) {
    size_t n = 0;
    while (n < maxlen && s[n]) n++;
    return n;
}

size_t wcslcpy(wchar_t *dst, const wchar_t *src, size_t siz) {
    size_t srclen = wcslen(src);
    if (siz > 0) {
        size_t copy = srclen < siz - 1 ? srclen : siz - 1;
        for (size_t i = 0; i < copy; i++) dst[i] = src[i];
        dst[copy] = L'\0';
    }
    return srclen;
}

size_t wcslcat(wchar_t *dst, const wchar_t *src, size_t siz) {
    size_t dlen = wcsnlen(dst, siz);
    if (dlen == siz) return dlen + wcslen(src);
    return dlen + wcslcpy(dst + dlen, src, siz - dlen);
}

/* Disable unused FreeBSD USB HID joystick probe inside SDL_bsdjoystick.c;
 * DualSense is driven directly via SDL_ps5joystick.c / libScePad. */
int hid_init(const char *file) { (void)file; return -1; }
int hid_get_item(void *s, void *h) { (void)s; (void)h; return 0; }
void hid_end_parse(void *s) { (void)s; }
void *hid_start_parse(void *d, int kind, int id) { (void)d; (void)kind; (void)id; return 0; }
int hid_get_data(const void *p, const void *h) { (void)p; (void)h; return 0; }
void hid_dispose_report_desc(void *d) { (void)d; }
void *hid_get_report_desc(int fd) { (void)fd; return 0; }
int hid_get_report_id(int fd) { (void)fd; return -1; }
int hid_report_size(void *d, int k, int id) { (void)d; (void)k; (void)id; return 0; }

#include <errno.h>
long ps5dl_readlink(const char *path, char *buf, unsigned long bufsiz) {
    (void)path; (void)buf; (void)bufsiz;
    errno = ENOSYS;
    return -1;
}


extern int ps5_mkstemps(char *tmpl, int suffixlen);
int ps5dl_mkstemp(char *tmpl) { return ps5_mkstemps(tmpl, 0); }

#include <netinet/in.h>
char *ps5dl___inet_ntoa(struct in_addr in) {
    static __thread char buf[16];
    uint32_t a = ntohl(in.s_addr);
    snprintf(buf, sizeof buf, "%u.%u.%u.%u", (a >> 24) & 0xff, (a >> 16) & 0xff, (a >> 8) & 0xff, a & 0xff);
    return buf;
}

/* ---- Real IPv4 + RFC 1035 UDP DNS resolver (replaces libps5platform EAI_FAIL stub) ---- */
#include <arpa/inet.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static _Atomic uint32_t g_dns_txid = 0x4D48;

static int mhgu_dns_skip_name(const uint8_t *buf, size_t len, size_t off, size_t *next_off) {
    size_t pos = off;
    int jumps = 0;
    int jumped = 0;
    while (pos < len) {
        uint8_t c = buf[pos];
        if (c == 0) {
            if (!jumped) *next_off = pos + 1;
            return 0;
        }
        if ((c & 0xC0) == 0xC0) {
            if (pos + 1 >= len) return -1;
            if (!jumped) *next_off = pos + 2;
            size_t ptr = ((size_t)(c & 0x3F) << 8) | buf[pos + 1];
            if (ptr >= len || ++jumps > 16) return -1;
            pos = ptr;
            jumped = 1;
            continue;
        }
        if ((c & 0xC0) != 0) return -1;
        pos += 1 + c;
        if (pos > len) return -1;
    }
    return -1;
}

static int mhgu_dns_query_a(const char *host, struct in_addr *out_addr) {
    static const char *const kResolvers[] = { "1.1.1.1", "8.8.8.8", "9.9.9.9" };
    if (!host || !*host || !out_addr) return -1;

    uint8_t pkt[512];
    memset(pkt, 0, sizeof(pkt));
    uint16_t txid = (uint16_t)(atomic_fetch_add(&g_dns_txid, 1) & 0xFFFFu);
    pkt[0] = (uint8_t)(txid >> 8);
    pkt[1] = (uint8_t)(txid & 0xFF);
    pkt[2] = 0x01; /* RD = 1 (recursion desired) */
    pkt[3] = 0x00;
    pkt[4] = 0x00;
    pkt[5] = 0x01; /* QDCOUNT = 1 */

    size_t qoff = 12;
    const char *p = host;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t llen = dot ? (size_t)(dot - p) : strlen(p);
        if (llen == 0 || llen > 63 || qoff + 1 + llen + 5 >= sizeof(pkt)) return -1;
        pkt[qoff++] = (uint8_t)llen;
        memcpy(pkt + qoff, p, llen);
        qoff += llen;
        p = dot ? dot + 1 : p + llen;
    }
    pkt[qoff++] = 0x00;
    pkt[qoff++] = 0x00; pkt[qoff++] = 0x01; /* QTYPE = A */
    pkt[qoff++] = 0x00; pkt[qoff++] = 0x01; /* QCLASS = IN */

    for (size_t i = 0; i < sizeof(kResolvers) / sizeof(kResolvers[0]); i++) {
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) continue;

        struct timeval tv;
        tv.tv_sec = 2;
        tv.tv_usec = 0;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        struct sockaddr_in srv;
        memset(&srv, 0, sizeof(srv));
        srv.sin_family = AF_INET;
        srv.sin_port = htons(53);
        inet_pton(AF_INET, kResolvers[i], &srv.sin_addr);

        ssize_t sent = sendto(fd, pkt, qoff, 0, (struct sockaddr *)&srv, sizeof(srv));
        if (sent != (ssize_t)qoff) {
            close(fd);
            continue;
        }

        uint8_t resp[512];
        ssize_t got = recvfrom(fd, resp, sizeof(resp), 0, NULL, NULL);
        close(fd);
        if (got < 12) continue;

        uint16_t rid = (uint16_t)(((uint16_t)resp[0] << 8) | resp[1]);
        uint8_t qr = (resp[2] >> 7) & 1;
        uint8_t rcode = resp[3] & 0x0F;
        uint16_t qdcount = (uint16_t)(((uint16_t)resp[4] << 8) | resp[5]);
        uint16_t ancount = (uint16_t)(((uint16_t)resp[6] << 8) | resp[7]);
        if (rid != txid || !qr || rcode != 0 || ancount == 0) continue;

        size_t off = 12;
        int ok = 1;
        for (uint16_t q = 0; q < qdcount; q++) {
            size_t nxt = off;
            if (mhgu_dns_skip_name(resp, (size_t)got, off, &nxt) != 0 || nxt + 4 > (size_t)got) {
                ok = 0;
                break;
            }
            off = nxt + 4;
        }
        if (!ok) continue;

        for (uint16_t a = 0; a < ancount; a++) {
            size_t nxt = off;
            if (mhgu_dns_skip_name(resp, (size_t)got, off, &nxt) != 0 || nxt + 10 > (size_t)got) break;
            uint16_t type = (uint16_t)(((uint16_t)resp[nxt] << 8) | resp[nxt + 1]);
            uint16_t cls  = (uint16_t)(((uint16_t)resp[nxt + 2] << 8) | resp[nxt + 3]);
            uint16_t rdlen = (uint16_t)(((uint16_t)resp[nxt + 8] << 8) | resp[nxt + 9]);
            size_t rdata = nxt + 10;
            if (rdata + rdlen > (size_t)got) break;
            if (type == 1 && cls == 1 && rdlen == 4) {
                memcpy(&out_addr->s_addr, resp + rdata, 4);
                fprintf(stderr, "[mhgu-ps5] dns: resolved %s -> %u.%u.%u.%u (via %s)\n",
                        host, resp[rdata], resp[rdata + 1], resp[rdata + 2], resp[rdata + 3], kResolvers[i]);
                fflush(stderr);
                return 0;
            }
            off = rdata + rdlen;
        }
    }
    fprintf(stderr, "[mhgu-ps5] dns: failed to resolve %s\n", host);
    fflush(stderr);
    return -1;
}

int mhgu_getaddrinfo(const char *node, const char *service,
                     const struct addrinfo *hints, struct addrinfo **res) {
    if (!res) return EAI_FAIL;
    *res = NULL;

    if (hints && hints->ai_family != AF_UNSPEC && hints->ai_family != AF_INET) {
        return EAI_FAMILY;
    }

    int port = 0;
    if (service && *service) {
        port = atoi(service);
        if (port < 0 || port > 65535) return EAI_NONAME;
    }

    struct in_addr addr;
    memset(&addr, 0, sizeof(addr));
    if (!node || !*node) {
        addr.s_addr = (hints && (hints->ai_flags & AI_PASSIVE)) ? htonl(INADDR_ANY) : htonl(INADDR_LOOPBACK);
    } else if (strcmp(node, "localhost") == 0) {
        addr.s_addr = htonl(INADDR_LOOPBACK);
    } else if (inet_pton(AF_INET, node, &addr) != 1) {
        if (hints && (hints->ai_flags & AI_NUMERICHOST)) return EAI_NONAME;
        if (mhgu_dns_query_a(node, &addr) != 0) return EAI_NONAME;
    }

    struct addrinfo *ai = (struct addrinfo *)calloc(1, sizeof(struct addrinfo));
    struct sockaddr_in *sa = (struct sockaddr_in *)calloc(1, sizeof(struct sockaddr_in));
    if (!ai || !sa) {
        free(ai);
        free(sa);
        return EAI_MEMORY;
    }

    sa->sin_family = AF_INET;
    sa->sin_port = htons((uint16_t)port);
    sa->sin_addr = addr;

    ai->ai_family = AF_INET;
    ai->ai_socktype = (hints && hints->ai_socktype) ? hints->ai_socktype : SOCK_STREAM;
    ai->ai_protocol = (hints && hints->ai_protocol) ? hints->ai_protocol
                    : (ai->ai_socktype == SOCK_DGRAM ? IPPROTO_UDP : IPPROTO_TCP);
    ai->ai_addrlen = sizeof(struct sockaddr_in);
    ai->ai_addr = (struct sockaddr *)sa;
    ai->ai_next = NULL;

    *res = ai;
    return 0;
}

void mhgu_freeaddrinfo(struct addrinfo *res) {
    while (res) {
        struct addrinfo *next = res->ai_next;
        free(res->ai_addr);
        free(res);
        res = next;
    }
}
