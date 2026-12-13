#pragma once
/* Minimal freestanding math.h for cross-compiling MHGURecomp game code
 * to x86_64-unknown-none-elf (PS5, -march=znver2) without WSL2 or libm.
 */
#include <stdint.h>

#define signbit(x) __builtin_signbit(x)
#define isnan(x)   __builtin_isnan(x)
#define isinf(x)   __builtin_isinf(x)

static inline float fabsf(float x) { return __builtin_fabsf(x); }
static inline double fabs(double x) { return __builtin_fabs(x); }

static inline float sqrtf(float x) { return __builtin_sqrtf(x); }
static inline double sqrt(double x) { return __builtin_sqrt(x); }

static inline float fmaf(float x, float y, float z) { return __builtin_fmaf(x, y, z); }
static inline double fma(double x, double y, double z) { return __builtin_fma(x, y, z); }

static inline float floorf(float x) { return __builtin_floorf(x); }
static inline double floor(double x) { return __builtin_floor(x); }

static inline float ceilf(float x) { return __builtin_ceilf(x); }
static inline double ceil(double x) { return __builtin_ceil(x); }

static inline float truncf(float x) { return __builtin_truncf(x); }
static inline double trunc(double x) { return __builtin_trunc(x); }

static inline float nearbyintf(float x) { return __builtin_nearbyintf(x); }
static inline double nearbyint(double x) { return __builtin_nearbyint(x); }

static inline float rintf(float x) { return __builtin_rintf(x); }
static inline double rint(double x) { return __builtin_rint(x); }

static inline float roundf(float x) {
    /* Hardware-exact round-half-away-from-zero without calling libm roundf */
    float t = __builtin_truncf(x);
    float d = x - t;
    if (d >= 0.5f) return t + 1.0f;
    if (d <= -0.5f) return t - 1.0f;
    return t;
}

static inline double round(double x) {
    /* Hardware-exact round-half-away-from-zero without calling libm round */
    double t = __builtin_trunc(x);
    double d = x - t;
    if (d >= 0.5) return t + 1.0;
    if (d <= -0.5) return t - 1.0;
    return t;
}

static inline double ldexp(double x, int exp) {
    /* Exact IEEE-754 scaling by 2^exp without calling libm ldexp */
    if (x == 0.0 || exp == 0 || x != x) return x;
    while (exp > 1023) { x *= 0x1p1023; exp -= 1023; }
    while (exp < -1022) { x *= 0x1p-1022; exp += 1022; }
    uint64_t scale_bits = (uint64_t)(exp + 1023) << 52;
    double scale;
    __builtin_memcpy(&scale, &scale_bits, sizeof(scale));
    return x * scale;
}

static inline float ldexpf(float x, int exp) {
    /* Exact IEEE-754 scaling by 2^exp without calling libm ldexpf */
    if (x == 0.0f || exp == 0 || x != x) return x;
    while (exp > 127) { x *= 0x1p127f; exp -= 127; }
    while (exp < -126) { x *= 0x1p-126f; exp += 126; }
    uint32_t scale_bits = (uint32_t)(exp + 127) << 23;
    float scale;
    __builtin_memcpy(&scale, &scale_bits, sizeof(scale));
    return x * scale;
}
