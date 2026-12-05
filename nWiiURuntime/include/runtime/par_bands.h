#pragma once

// heapscan NWIIU_SCAN_COPY_FAST: runs fn(begin, end) over `bands` contiguous
// slices of [0, n) on the libdispatch worker pool (macOS), serially elsewhere
// or when n is small. Each slice writes disjoint output, so the result is the
// same as one fn(0, n) call.

#include <cstddef>
#include <utility>

#if defined(__APPLE__)
#include <dispatch/dispatch.h>
#endif

namespace nwii::runtime {

template <class Fn>
void parallel_bands(size_t n, size_t bands, Fn&& fn) {
    if (bands <= 1 || n < bands * 64) {
        fn(size_t{0}, n);
        return;
    }
#if defined(__APPLE__)
    struct Ctx {
        Fn* fn;
        size_t n;
        size_t bands;
    } ctx{&fn, n, bands};
    dispatch_apply_f(bands, DISPATCH_APPLY_AUTO, &ctx, [](void* p, size_t i) {
        auto* c = static_cast<Ctx*>(p);
        const size_t begin = c->n * i / c->bands;
        const size_t end = c->n * (i + 1) / c->bands;
        (*c->fn)(begin, end);
    });
#else
    for (size_t i = 0; i < bands; ++i) fn(n * i / bands, n * (i + 1) / bands);
#endif
}

}  // namespace nwii::runtime
