#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void ps5_ime_update(bool active, const char *initial, int max_chars);
bool ps5_ime_active(void);

#ifdef __cplusplus
}
#endif
