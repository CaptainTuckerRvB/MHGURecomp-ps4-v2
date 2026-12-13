// A sandboxed PS5 title cannot chdir. Resolve relative paths at the application
// boundary. The default virtual cwd points at /data/mhgu.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char cwd[PATH_MAX] = "/data/mhgu";
static pthread_mutex_t cwd_lock = PTHREAD_MUTEX_INITIALIZER;

static const char *absolute(const char *path, char out[PATH_MAX]) {
    if (!path || !*path) { errno = ENOENT; return NULL; }
    if (*path == '/') return path;
    pthread_mutex_lock(&cwd_lock);
    int length = snprintf(out, PATH_MAX, "%s/%s", cwd, path);
    pthread_mutex_unlock(&cwd_lock);
    if (length < 0 || length >= PATH_MAX) { errno = ENAMETOOLONG; return NULL; }
    return out;
}

int __real_stat(const char *, struct stat *);
int __real_mkdir(const char *, mode_t);
int __real_rmdir(const char *);
int __real_unlink(const char *);
int __real_remove(const char *);
int __real_rename(const char *, const char *);
int __real_open(const char *, int, ...);
FILE *__real_fopen(const char *, const char *);

/* Provided by libps5platform.a; bound via --defsym=opendir=mhgu_opendir and
 * --defsym=access=mhgu_access in link-title.sh to avoid --wrap/--defsym collision. */
extern DIR *ps5_opendir(const char *);
extern int ps5_access(const char *, int);

static char *native_realpath(const char *path, char *resolved) {
    char out[PATH_MAX];
    struct stat status;
    size_t length = 0;

    if (!path || !*path) {
        errno = path ? ENOENT : EINVAL;
        return NULL;
    }
    if (*path != '/') {
        errno = EINVAL;
        return NULL;
    }
    for (const char *part = path; *part;) {
        while (*part == '/') part++;
        size_t size = strcspn(part, "/");
        if (size == 2 && part[0] == '.' && part[1] == '.') {
            while (length > 0 && out[--length] != '/')
                ;
        } else if (size > 0 && !(size == 1 && part[0] == '.')) {
            if (length + 1 + size >= sizeof out) {
                errno = ENAMETOOLONG;
                return NULL;
            }
            out[length++] = '/';
            memcpy(out + length, part, size);
            length += size;
        }
        part += size;
    }
    if (length == 0) out[length++] = '/';
    out[length] = '\0';
    if (__real_stat(out, &status) != 0) {
        errno = ENOENT;
        return NULL;
    }
    if (!resolved) {
        resolved = malloc(PATH_MAX);
        if (!resolved) return NULL;
    }
    memcpy(resolved, out, length + 1);
    return resolved;
}

#define ONE_PATH(name, extra_decl, extra_arg) \
    int __wrap_##name(const char *path extra_decl) { \
        char buffer[PATH_MAX]; const char *p = absolute(path, buffer); \
        return p ? __real_##name(p extra_arg) : -1; \
    }
#define COMMA ,
ONE_PATH(stat, COMMA struct stat *s, COMMA s)
int __wrap_mkdir(const char *path, mode_t mode) {
    char buffer[PATH_MAX];
    const char *p = absolute(path, buffer);
    if (!p) return -1;
    int rc = __real_mkdir(p, mode);
    if (rc == 0 && strncmp(p, "/data/", 6) == 0) chmod(p, 0777);
    return rc;
}
ONE_PATH(rmdir, , )
ONE_PATH(unlink, , )
ONE_PATH(remove, , )

/* lstat fails on sandboxed PS5 titles (matching PS5_Shipwright); titles hold no symlinks. */
int __wrap_lstat(const char *path, struct stat *s) {
    char buffer[PATH_MAX];
    const char *p = absolute(path, buffer);
    return p ? __real_stat(p, s) : -1;
}

int mhgu_access(const char *path, int mode) {
    char buffer[PATH_MAX];
    const char *p = absolute(path, buffer);
    return p ? ps5_access(p, mode) : -1;
}

int __wrap_open(const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & O_CREAT) { va_list args; va_start(args, flags); mode = va_arg(args, int); va_end(args); }
    char buffer[PATH_MAX]; const char *p = absolute(path, buffer);
    if (!p) return -1;
    int fd = __real_open(p, flags, mode);
    if (fd >= 0 && (flags & O_CREAT) && strncmp(p, "/data/", 6) == 0) chmod(p, 0666);
    return fd;
}
FILE *__wrap_fopen(const char *path, const char *mode) {
    char buffer[PATH_MAX]; const char *p = absolute(path, buffer);
    if (!p) return NULL;
    FILE *f = __real_fopen(p, mode);
    if (f && mode && (strchr(mode, 'w') || strchr(mode, 'a')) && strncmp(p, "/data/", 6) == 0) chmod(p, 0666);
    return f;
}
DIR *mhgu_opendir(const char *path) {
    char buffer[PATH_MAX];
    const char *p = absolute(path, buffer);
    return p ? ps5_opendir(p) : NULL;
}
char *__wrap_realpath(const char *path, char *resolved) {
    char buffer[PATH_MAX]; const char *p = absolute(path, buffer);
    return p ? native_realpath(p, resolved) : NULL;
}
int __wrap_rename(const char *from, const char *to) {
    char a[PATH_MAX], b[PATH_MAX];
    const char *pa = absolute(from, a), *pb = absolute(to, b);
    return pa && pb ? __real_rename(pa, pb) : -1;
}
char *__wrap_getcwd(char *out, size_t size) {
    pthread_mutex_lock(&cwd_lock);
    size_t length = strlen(cwd) + 1;
    bool allocated = !out;
    if (!out) { if (!size) size = length; out = malloc(size); }
    if (!out || size < length) {
        if (allocated) free(out);
        pthread_mutex_unlock(&cwd_lock); errno = size < length ? ERANGE : ENOMEM; return NULL;
    }
    memcpy(out, cwd, length);
    pthread_mutex_unlock(&cwd_lock);
    return out;
}
int __wrap_chdir(const char *path) {
    char buffer[PATH_MAX], resolved[PATH_MAX];
    const char *p = absolute(path, buffer);
    struct stat st;
    if (!p || !native_realpath(p, resolved) || __real_stat(resolved, &st)) return -1;
    if (!S_ISDIR(st.st_mode)) { errno = ENOTDIR; return -1; }
    pthread_mutex_lock(&cwd_lock);
    strcpy(cwd, resolved);
    pthread_mutex_unlock(&cwd_lock);
    return 0;
}
