// cscombo3 NWIIU_GPU_TIME (diagnostic, default off): see runtime/gpu_time.h.
// Compiled as Objective-C++ on Apple (CMake adds -x objective-c++ -fobjc-arc).
// Only called when NWIIU_GPU_TIME is set: with the env unset nothing here runs.
#include "runtime/gpu_time.h"

#include <cstdio>
#include <mutex>

#if defined(__APPLE__) && defined(__OBJC__)
#import <Metal/Metal.h>
#include <objc/runtime.h>

namespace {

using CommitFn = void (*)(id, SEL);
// One slot per distinct commit Method (command buffers from the plain and the
// unretained-references factory may be different classes).
constexpr int kSlots = 2;
CommitFn g_orig[kSlots]{};
Method g_method[kSlots]{};

void add_handler(id self) {
    const uint32_t frame =
        nwii::runtime::gputime::commit_frame().load(std::memory_order_relaxed);
    [(id<MTLCommandBuffer>)self addCompletedHandler:^(id<MTLCommandBuffer> cb) {
        const double s = cb.GPUStartTime;
        const double e = cb.GPUEndTime;
        if (s > 0.0 && e > s) nwii::runtime::gputime::agg().add(frame, s, e);
    }];
}
void commit0(id self, SEL cmd) {
    add_handler(self);
    g_orig[0](self, cmd);
}
void commit1(id self, SEL cmd) {
    add_handler(self);
    g_orig[1](self, cmd);
}
constexpr CommitFn kHooks[kSlots] = {commit0, commit1};

int hook_class(Class c, int used) {
    Method m = class_getInstanceMethod(c, @selector(commit));
    if (m == nullptr) return used;
    for (int i = 0; i < used; ++i)
        if (g_method[i] == m) return used;
    if (used >= kSlots) return used;
    g_method[used] = m;
    g_orig[used] = reinterpret_cast<CommitFn>(
        method_setImplementation(m, reinterpret_cast<IMP>(kHooks[used])));
    return used + 1;
}

}  // namespace

namespace nwii::runtime::gputime {
bool install_metal_hook() {
    static std::once_flag once;
    static int hooked = 0;
    std::call_once(once, [] {
        @autoreleasepool {
            id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
            id<MTLCommandQueue> q = [dev newCommandQueue];
            if (q == nil) return;
            Class a = object_getClass([q commandBuffer]);
            Class b = object_getClass([q commandBufferWithUnretainedReferences]);
            hooked = hook_class(a, 0);
            hooked = hook_class(b, hooked);
            std::fprintf(stderr, "GPU-TIME hook=%d class=%s%s%s mode=%d lag=%u\n", hooked,
                         class_getName(a), a == b ? "" : ",", a == b ? "" : class_getName(b),
                         mode(), kLag);
        }
    });
    return hooked > 0;
}
}  // namespace nwii::runtime::gputime

#else
namespace nwii::runtime::gputime {
bool install_metal_hook() {
    std::fprintf(stderr, "GPU-TIME hook=0 (no Metal)\n");
    return false;
}
}  // namespace nwii::runtime::gputime
#endif
