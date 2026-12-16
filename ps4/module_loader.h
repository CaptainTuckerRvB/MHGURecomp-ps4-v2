#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Loads mhgugame.so with W^X permissions and resolves its runtime imports.
bool ps4_gamelib_load(const char *path, const void **out_tables, const uint32_t **out_cpu_needs,
                      char *why, size_t why_size);

#ifdef __cplusplus
}
#endif
