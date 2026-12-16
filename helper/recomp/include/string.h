#pragma once
/* Minimal freestanding string.h for cross-compiling MHGURecomp game code
 * to x86_64-pc-freebsd12-elf (PS4) without depending on host libc.
 */
#include <stddef.h>

static inline void *memcpy(void *dst, const void *src, size_t n) {
    return __builtin_memcpy(dst, src, n);
}
static inline void *memmove(void *dst, const void *src, size_t n) {
    return __builtin_memmove(dst, src, n);
}
static inline void *memset(void *dst, int c, size_t n) {
    return __builtin_memset(dst, c, n);
}
static inline int memcmp(const void *a, const void *b, size_t n) {
    return __builtin_memcmp(a, b, n);
}
static inline size_t strlen(const char *s) {
    return __builtin_strlen(s);
}
static inline int strcmp(const char *a, const char *b) {
    return __builtin_strcmp(a, b);
}
