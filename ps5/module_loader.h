#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Loads a position-independent ELF64 ET_DYN game module (mhgugame.so) using
// W^X memory protection (PROT_READ|PROT_WRITE for load+reloc, then mprotect
// to segment flags) and resolves its 76 runtime imports against eboot.bin.
bool ps5_gamelib_load(const char *path, const void **out_tables, const uint32_t **out_cpu_needs,
                      char *why, size_t why_size);

#ifdef __cplusplus
}
#endif
