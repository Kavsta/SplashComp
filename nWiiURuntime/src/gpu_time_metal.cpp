// cscombo3 NWIIU_GPU_TIME (diagnostic, default off): see runtime/gpu_time.h.
// Compiled as Objective-C++ on Apple (CMake adds -x objective-c++ -fobjc-arc).
// Only called when NWIIU_GPU_TIME is set: with the env unset nothing here runs.
#include "runtime/gpu_time.h"

#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(__APPLE__) && defined(__OBJC__)
#import <Metal/Metal.h>
#include <mach/mach_time.h>
#include <objc/runtime.h>
#include <time.h>

namespace {

namespace ge = nwii::runtime::gpuenc;

// ---- csgpu NWIIU_GPU_ENC: per-encoder counter samples -------------------
// Hooks are plain C (void* in / out) so ARC never touches the passthrough
// objects; only the copied pass descriptors are ARC objects.
constexpr NSUInteger kSamples = 4096;   // 32 KB per sample buffer
constexpr int kMaxBuffers = 256;
struct EncInfo {
    ge::Enc enc;
    uint32_t idx{};
    uint32_t nsamp{};
    void* encoder{};
    std::vector<std::pair<const std::string*, uint32_t>> pipes;
    const std::string* cur{};
};
struct CbState {
    id<MTLCounterSampleBuffer> sb;
    uint32_t next{};
    std::vector<EncInfo*> encs;
};
std::mutex g_em;
std::unordered_map<void*, CbState*> g_cbs;
std::unordered_map<void*, EncInfo*> g_encs;
std::unordered_map<void*, const std::string*> g_pipe_tags;
std::unordered_set<std::string> g_tag_strings;
std::vector<id<MTLCounterSampleBuffer>> g_pool;
int g_buffers = 0;
uint64_t g_unsampled = 0;
id<MTLDevice> g_dev;
id<MTLCounterSet> g_ts;
double g_ns_per_tick = 1.0;
MTLTimestamp g_c0 = 0, g_g0 = 0;
bool g_calibrated = false;
const std::string kNoPipe = "?";
thread_local bool t_reent = false;
thread_local void* t_enc = nullptr;
thread_local EncInfo* t_info = nullptr;

using EncFn1 = void* (*)(void*, SEL, void*);
using EncFn0 = void* (*)(void*, SEL);
using EncFnU = void* (*)(void*, SEL, NSUInteger);
EncFn1 o_render = nullptr, o_compute_desc = nullptr, o_blit_desc = nullptr;
EncFn0 o_compute = nullptr, o_blit = nullptr;
EncFnU o_compute_type = nullptr;
using PipeFn = void (*)(void*, SEL, void*);
PipeFn o_setpipe = nullptr;
using DrawIdxFn = void (*)(void*, SEL, NSUInteger, NSUInteger, NSUInteger, void*, NSUInteger,
                           NSUInteger, NSInteger, NSUInteger);
DrawIdxFn o_drawidx = nullptr;
using DrawFn = void (*)(void*, SEL, NSUInteger, NSUInteger, NSUInteger, NSUInteger, NSUInteger);
DrawFn o_draw = nullptr;
using NewPipeFn = void* (*)(void*, SEL, void*, void**);
NewPipeFn o_newpipe = nullptr;

// Sample buffer for the command buffer (lock held).
CbState* cb_state(void* cb) {
    auto it = g_cbs.find(cb);
    if (it != g_cbs.end()) return it->second;
    id<MTLCounterSampleBuffer> sb = nil;
    if (!g_pool.empty()) {
        sb = g_pool.back();
        g_pool.pop_back();
    } else if (g_buffers < kMaxBuffers && g_ts != nil) {
        MTLCounterSampleBufferDescriptor* d = [MTLCounterSampleBufferDescriptor new];
        d.counterSet = g_ts;
        d.storageMode = MTLStorageModeShared;
        d.sampleCount = kSamples;
        NSError* err = nil;
        sb = [g_dev newCounterSampleBufferWithDescriptor:d error:&err];
        if (sb != nil) ++g_buffers;
    }
    if (sb == nil) return nullptr;
    auto* st = new CbState;
    st->sb = sb;
    g_cbs.emplace(cb, st);
    return st;
}

// Reserves n sample slots; returns false when unsampled (lock taken inside).
bool reserve(void* cb, uint32_t n, CbState*& st, uint32_t& idx) {
    std::lock_guard<std::mutex> lock(g_em);
    st = cb_state(cb);
    if (st == nullptr || st->next + n > kSamples) {
        ++g_unsampled;
        return false;
    }
    idx = st->next;
    st->next += n;
    return true;
}

void attach(CbState* st, uint32_t idx, uint32_t n, void* encoder, char kind, std::string sig) {
    auto* e = new EncInfo;
    e->enc.kind = kind;
    e->enc.sig = std::move(sig);
    e->idx = idx;
    e->nsamp = n;
    e->encoder = encoder;
    {
        std::lock_guard<std::mutex> lock(g_em);
        st->encs.push_back(e);
        g_encs[encoder] = e;
    }
    t_enc = encoder;
    t_info = e;
}

char load_char(MTLLoadAction a) {
    return a == MTLLoadActionLoad ? 'L' : a == MTLLoadActionClear ? 'C' : 'D';
}
char store_char(MTLStoreAction a) {
    switch (a) {
        case MTLStoreActionStore: return 'S';
        case MTLStoreActionDontCare: return 'D';
        case MTLStoreActionMultisampleResolve: return 'R';
        case MTLStoreActionStoreAndMultisampleResolve: return 'B';
        default: return 'U';
    }
}
std::string render_sig(MTLRenderPassDescriptor* d) {
    std::string s;
    char buf[64];
    bool sized = false;
    std::string fmts, ls;
    for (NSUInteger i = 0; i < 8; ++i) {
        MTLRenderPassColorAttachmentDescriptor* c = d.colorAttachments[i];
        if (c.texture == nil) continue;
        if (!sized) {
            std::snprintf(buf, sizeof buf, "%lux%lu", (unsigned long)c.texture.width,
                          (unsigned long)c.texture.height);
            s = buf;
            if (c.texture.sampleCount > 1) {
                std::snprintf(buf, sizeof buf, "x%lu", (unsigned long)c.texture.sampleCount);
                s += buf;
            }
            sized = true;
        }
        std::snprintf(buf, sizeof buf, "%s%lu", fmts.empty() ? "" : ".",
                      (unsigned long)c.texture.pixelFormat);
        fmts += buf;
        ls += load_char(c.loadAction);
        ls += store_char(c.storeAction);
    }
    MTLRenderPassDepthAttachmentDescriptor* dp = d.depthAttachment;
    if (dp.texture != nil) {
        if (!sized) {
            std::snprintf(buf, sizeof buf, "%lux%lu", (unsigned long)dp.texture.width,
                          (unsigned long)dp.texture.height);
            s = buf;
        }
        std::snprintf(buf, sizeof buf, " d%lu%c%c", (unsigned long)dp.texture.pixelFormat,
                      load_char(dp.loadAction), store_char(dp.storeAction));
        fmts += buf;
    }
    if (!sized && dp.texture == nil) s = "noatt";
    s += " c" + fmts + " " + ls;
    if (const char* tag = ge::thread_enc_tag()) s += std::string(" ") + tag;
    return s;
}

void* hk_render(void* self, SEL cmd, void* desc) {
    CbState* st = nullptr;
    uint32_t idx = 0;
    if (t_reent || desc == nullptr || !reserve(self, 4, st, idx)) return o_render(self, cmd, desc);
    MTLRenderPassDescriptor* d = [(__bridge MTLRenderPassDescriptor*)desc copy];
    MTLRenderPassSampleBufferAttachmentDescriptor* a = d.sampleBufferAttachments[0];
    a.sampleBuffer = st->sb;
    a.startOfVertexSampleIndex = idx;
    a.endOfVertexSampleIndex = idx + 1;
    a.startOfFragmentSampleIndex = idx + 2;
    a.endOfFragmentSampleIndex = idx + 3;
    t_reent = true;
    void* enc = o_render(self, cmd, (__bridge void*)d);
    t_reent = false;
    if (enc != nullptr) attach(st, idx, 4, enc, 'R', render_sig(d));
    return enc;
}

std::string tag_sig() {
    const char* tag = ge::thread_enc_tag();
    return tag != nullptr ? tag : "-";
}
void* compute_with(void* self, MTLDispatchType type, MTLComputePassDescriptor* given) {
    CbState* st = nullptr;
    uint32_t idx = 0;
    if (o_compute_desc == nullptr || !reserve(self, 2, st, idx)) return nullptr;
    MTLComputePassDescriptor* d =
        given != nil ? [given copy] : [MTLComputePassDescriptor computePassDescriptor];
    if (given == nil) d.dispatchType = type;
    MTLComputePassSampleBufferAttachmentDescriptor* a = d.sampleBufferAttachments[0];
    a.sampleBuffer = st->sb;
    a.startOfEncoderSampleIndex = idx;
    a.endOfEncoderSampleIndex = idx + 1;
    t_reent = true;
    void* enc = o_compute_desc(self, @selector(computeCommandEncoderWithDescriptor:),
                               (__bridge void*)d);
    t_reent = false;
    if (enc != nullptr) attach(st, idx, 2, enc, 'C', tag_sig());
    return enc;
}
void* hk_compute(void* self, SEL cmd) {
    if (!t_reent)
        if (void* e = compute_with(self, MTLDispatchTypeSerial, nil)) return e;
    return o_compute(self, cmd);
}
void* hk_compute_type(void* self, SEL cmd, NSUInteger type) {
    if (!t_reent)
        if (void* e = compute_with(self, (MTLDispatchType)type, nil)) return e;
    return o_compute_type(self, cmd, type);
}
void* hk_compute_desc(void* self, SEL cmd, void* desc) {
    if (!t_reent && desc != nullptr)
        if (void* e = compute_with(self, MTLDispatchTypeSerial,
                                   (__bridge MTLComputePassDescriptor*)desc))
            return e;
    return o_compute_desc(self, cmd, desc);
}
void* blit_with(void* self, MTLBlitPassDescriptor* given) {
    CbState* st = nullptr;
    uint32_t idx = 0;
    if (o_blit_desc == nullptr || !reserve(self, 2, st, idx)) return nullptr;
    MTLBlitPassDescriptor* d = given != nil ? [given copy] : [MTLBlitPassDescriptor blitPassDescriptor];
    MTLBlitPassSampleBufferAttachmentDescriptor* a = d.sampleBufferAttachments[0];
    a.sampleBuffer = st->sb;
    a.startOfEncoderSampleIndex = idx;
    a.endOfEncoderSampleIndex = idx + 1;
    t_reent = true;
    void* enc = o_blit_desc(self, @selector(blitCommandEncoderWithDescriptor:), (__bridge void*)d);
    t_reent = false;
    if (enc != nullptr) attach(st, idx, 2, enc, 'B', tag_sig());
    return enc;
}
void* hk_blit(void* self, SEL cmd) {
    if (!t_reent)
        if (void* e = blit_with(self, nil)) return e;
    return o_blit(self, cmd);
}
void* hk_blit_desc(void* self, SEL cmd, void* desc) {
    if (!t_reent && desc != nullptr)
        if (void* e = blit_with(self, (__bridge MTLBlitPassDescriptor*)desc)) return e;
    return o_blit_desc(self, cmd, desc);
}

EncInfo* info_for(void* enc) {
    if (t_enc == enc) return t_info;
    std::lock_guard<std::mutex> lock(g_em);
    auto it = g_encs.find(enc);
    if (it == g_encs.end()) return nullptr;
    t_enc = enc;
    t_info = it->second;
    return t_info;
}
void hk_setpipe(void* self, SEL cmd, void* pipe) {
    if (EncInfo* e = info_for(self)) {
        std::lock_guard<std::mutex> lock(g_em);
        auto it = g_pipe_tags.find(pipe);
        e->cur = it != g_pipe_tags.end() ? it->second : &kNoPipe;
    }
    o_setpipe(self, cmd, pipe);
}
void count_draw(void* self) {
    EncInfo* e = info_for(self);
    if (e == nullptr) return;
    ++e->enc.draws;
    const std::string* p = e->cur != nullptr ? e->cur : &kNoPipe;
    for (auto it = e->pipes.rbegin(); it != e->pipes.rend(); ++it)
        if (it->first == p) {
            ++it->second;
            return;
        }
    e->pipes.emplace_back(p, 1);
}
void hk_drawidx(void* self, SEL cmd, NSUInteger prim, NSUInteger count, NSUInteger type, void* buf,
                NSUInteger off, NSUInteger inst, NSInteger base_vertex, NSUInteger base_inst) {
    count_draw(self);
    o_drawidx(self, cmd, prim, count, type, buf, off, inst, base_vertex, base_inst);
}
void hk_draw(void* self, SEL cmd, NSUInteger prim, NSUInteger start, NSUInteger count,
             NSUInteger inst, NSUInteger base_inst) {
    count_draw(self);
    o_draw(self, cmd, prim, start, count, inst, base_inst);
}
void* hk_newpipe(void* self, SEL cmd, void* desc, void** err) {
    void* p = o_newpipe(self, cmd, desc, err);
    const std::string& tag = ge::thread_pipe_tag();
    if (p != nullptr && !tag.empty()) {
        std::lock_guard<std::mutex> lock(g_em);
        g_pipe_tags[p] = &*g_tag_strings.insert(tag).first;
    }
    return p;
}

uint64_t cpu_now_like(MTLTimestamp c) {
    // sampleTimestamps' CPU value: mach ticks or ns? Pick the closer clock.
    const uint64_t mach = mach_absolute_time();
    const uint64_t ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    const uint64_t dm = mach > c ? mach - c : c - mach;
    const uint64_t dn = ns > c ? ns - c : c - ns;
    return dm < dn ? 1 : 0;
}

// Completion: resolve the samples, hand the encoders over, recycle.
void finish_cb(void* cb, uint32_t frame) {
    CbState* st = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_em);
        auto it = g_cbs.find(cb);
        if (it == g_cbs.end()) return;
        st = it->second;
        g_cbs.erase(it);
        for (EncInfo* e : st->encs) {
            auto f = g_encs.find(e->encoder);
            if (f != g_encs.end() && f->second == e) g_encs.erase(f);
        }
    }
    if (!g_calibrated) {
        MTLTimestamp c = 0, g = 0;
        [g_dev sampleTimestamps:&c gpuTimestamp:&g];
        if (g > g_g0 && c > g_c0 && (g - g_g0) > 0) {
            double cpu_ns = static_cast<double>(c - g_c0);
            if (cpu_now_like(c) == 1) {
                mach_timebase_info_data_t tb;
                mach_timebase_info(&tb);
                cpu_ns = cpu_ns * tb.numer / tb.denom;
            }
            if (cpu_ns > 5e8) {
                g_ns_per_tick = cpu_ns / static_cast<double>(g - g_g0);
                g_calibrated = true;
                std::fprintf(stderr, "GPU-ENC calib ns_per_tick=%.6f buffers=%d unsampled=%llu\n",
                             g_ns_per_tick, g_buffers, (unsigned long long)g_unsampled);
            }
        }
    }
    std::vector<ge::Enc> out;
    if (st->next > 0) {
        NSData* data = [st->sb resolveCounterRange:NSMakeRange(0, st->next)];
        const auto* ts = data != nil ? static_cast<const MTLCounterResultTimestamp*>(data.bytes)
                                     : nullptr;
        const size_t n = data != nil ? data.length / sizeof(MTLCounterResultTimestamp) : 0;
        auto at = [&](uint32_t i) -> uint64_t {
            if (ts == nullptr || i >= n) return 0;
            const uint64_t v = ts[i].timestamp;
            if (v == MTLCounterErrorValue || v == 0) return 0;
            return static_cast<uint64_t>(static_cast<double>(v) * g_ns_per_tick);
        };
        for (EncInfo* e : st->encs) {
            ge::Enc enc = std::move(e->enc);
            enc.v0 = at(e->idx);
            enc.v1 = at(e->idx + 1);
            if (e->nsamp == 4) {
                enc.f0 = at(e->idx + 2);
                enc.f1 = at(e->idx + 3);
            }
            for (const auto& [p, d] : e->pipes) enc.pipes.emplace_back(*p, d);
            out.push_back(std::move(enc));
        }
    }
    for (EncInfo* e : st->encs) delete e;
    {
        std::lock_guard<std::mutex> lock(g_em);
        g_pool.push_back(st->sb);
    }
    delete st;
    if (!out.empty()) ge::store().add(frame, std::move(out));
}

template <typename Fn>
bool swz(Class c, SEL sel, IMP hook, Fn& orig) {
    Method m = class_getInstanceMethod(c, sel);
    if (m == nullptr) return false;
    orig = reinterpret_cast<Fn>(method_setImplementation(m, hook));
    return true;
}

int install_enc_hooks(id<MTLDevice> dev, id<MTLCommandQueue> q, Class cbc) {
    g_dev = dev;
    for (id<MTLCounterSet> s in dev.counterSets)
        if ([s.name isEqualToString:MTLCommonCounterSetTimestamp]) g_ts = s;
    if (g_ts == nil || ![dev supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary]) {
        std::fprintf(stderr, "GPU-ENC off: no stage-boundary timestamp sampling\n");
        return 0;
    }
    [dev sampleTimestamps:&g_c0 gpuTimestamp:&g_g0];
    int n = 0;
    n += swz(cbc, @selector(renderCommandEncoderWithDescriptor:), (IMP)hk_render, o_render);
    n += swz(cbc, @selector(computeCommandEncoderWithDescriptor:), (IMP)hk_compute_desc,
             o_compute_desc);
    n += swz(cbc, @selector(computeCommandEncoder), (IMP)hk_compute, o_compute);
    n += swz(cbc, @selector(computeCommandEncoderWithDispatchType:), (IMP)hk_compute_type,
             o_compute_type);
    n += swz(cbc, @selector(blitCommandEncoderWithDescriptor:), (IMP)hk_blit_desc, o_blit_desc);
    n += swz(cbc, @selector(blitCommandEncoder), (IMP)hk_blit, o_blit);
    // concrete render encoder class: one throwaway pass on a tiny target
    MTLTextureDescriptor* td =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                           width:4 height:4 mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget;
    td.storageMode = MTLStorageModePrivate;
    id<MTLTexture> t = [dev newTextureWithDescriptor:td];
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = t;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    t_reent = true;
    id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:rp];
    t_reent = false;
    Class rec = object_getClass(re);
    [re endEncoding];
    [cb commit];
    n += swz(rec, @selector(setRenderPipelineState:), (IMP)hk_setpipe, o_setpipe);
    n += swz(rec,
             @selector(drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:
                           instanceCount:baseVertex:baseInstance:),
             (IMP)hk_drawidx, o_drawidx);
    n += swz(rec, @selector(drawPrimitives:vertexStart:vertexCount:instanceCount:baseInstance:),
             (IMP)hk_draw, o_draw);
    n += swz(object_getClass(dev), @selector(newRenderPipelineStateWithDescriptor:error:),
             (IMP)hk_newpipe, o_newpipe);
    std::fprintf(stderr, "GPU-ENC hooks=%d/10 cb=%s enc=%s dev=%s\n", n, class_getName(cbc),
                 class_getName(rec), class_getName(object_getClass(dev)));
    return n;
}

using CommitFn = void (*)(id, SEL);
// One slot per distinct commit Method (command buffers from the plain and the
// unretained-references factory may be different classes).
constexpr int kSlots = 2;
CommitFn g_orig[kSlots]{};
Method g_method[kSlots]{};

void add_handler(id self) {
    const uint32_t frame =
        nwii::runtime::gputime::commit_frame().load(std::memory_order_relaxed);
    const bool enc = ge::on();
    [(id<MTLCommandBuffer>)self addCompletedHandler:^(id<MTLCommandBuffer> cb) {
        const double s = cb.GPUStartTime;
        const double e = cb.GPUEndTime;
        if (enc) finish_cb((__bridge void*)cb, frame);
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
            if (hooked > 0 && nwii::runtime::gpuenc::on()) {
                install_enc_hooks(dev, q, a);
                if (b != a) {
                    // second class: same selectors, separate originals are not kept;
                    // report it so a run can tell encoders there go unsampled
                    std::fprintf(stderr, "GPU-ENC note: unretained cb class %s not hooked\n",
                                 class_getName(b));
                }
            }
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
