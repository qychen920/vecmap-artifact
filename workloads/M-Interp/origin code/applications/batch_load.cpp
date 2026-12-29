#include "batch_load.h"

void load_texels(const float* const* addresses, float* __restrict values, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        values[i] = *addresses[i];
    }
}
