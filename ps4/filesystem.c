#include "filesystem.h"

#include <ps4_kit_io.h>

int mhgu_ps4_tidy_path(const char *path, char *out, size_t out_size)
{
    return ps4_kit_tidy_path(path, out, out_size);
}
