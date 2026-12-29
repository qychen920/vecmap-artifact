// The loads that take the page faults of this workload, in a loop of their own.
//
// Plain C++: the caller first collects the addresses of a batch, then loads all
// of them here, then uses the values. The loop has no dependences between its
// iterations, so the compiler can vectorize it. See pfpa/ in the artifact for
// the same file as LLVM IR with the load marked.
#pragma once

#include <cstddef>

// values[i] = *addresses[i]: the first channel of the selected texels.
void load_texels(const float* const* addresses, float* __restrict values, size_t count);
