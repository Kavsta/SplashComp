#include "runtime/shader_optimizer.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>

#ifdef NWIIU_HAVE_SPIRV_OPTIMIZER
#include <spirv-tools/libspirv.hpp>
#include <spirv-tools/optimizer.hpp>
#include <spirv/unified1/spirv.hpp>
#endif

namespace nwii::runtime::spirvopt {

bool available() {
#ifdef NWIIU_HAVE_SPIRV_OPTIMIZER
    return true;
#else
    return false;
#endif
}

bool enabled() {
    static const bool value = [] {
        const char* v = std::getenv("NWIIU_SHADER_OPTIMIZE");
        return v != nullptr && v[0] == '1' && available();
    }();
    return value;
}

namespace {
std::atomic<uint64_t> g_runs{0};
}

uint64_t runs() { return g_runs.load(std::memory_order_relaxed); }

std::vector<uint32_t> optimize_fragment(const std::vector<uint32_t>& input) {
    g_runs.fetch_add(1, std::memory_order_relaxed);
#ifdef NWIIU_HAVE_SPIRV_OPTIMIZER
    // Translations are much smaller than this. Bound work on corrupt modules
    // and reject growth instead of retaining a huge unrolled driver shader.
    constexpr size_t kMaxWords = 1u << 20;
    if (input.size() < 5 || input.size() > kMaxWords ||
        input.front() != spv::MagicNumber) return input;
    auto hinted = input;
    size_t at = 5;
    unsigned loops = 0;
    while (at < hinted.size()) {
        const uint32_t count = hinted[at] >> 16;
        const uint32_t op = hinted[at] & 0xFFFFu;
        if (count == 0 || count > hinted.size() - at) return input;
        // The translator initializes R[128] in a loop. Unrolling that loop
        // lets scalar replacement remove unused registers. Respect explicit
        // guest/translator loop controls; this remains an optimization hint.
        if (op == spv::OpLoopMerge && count == 4 &&
            hinted[at + 3] == spv::LoopControlMaskNone) {
            hinted[at + 3] = spv::LoopControlUnrollMask;
            ++loops;
        }
        at += count;
    }
    spvtools::Optimizer optimizer(SPV_ENV_VULKAN_1_0);
    optimizer.SetMessageConsumer([](spv_message_level_t, const char*,
                                    const spv_position_t&, const char* message) {
        std::fprintf(stderr, "SHADER-OPT-MESSAGE %s\n", message);
    });
    optimizer.RegisterPerformancePasses(true);
    spvtools::OptimizerOptions options;
    options.set_preserve_bindings(true);
    options.set_preserve_spec_constants(true);
    std::vector<uint32_t> result;
    if (!optimizer.Run(hinted.data(), hinted.size(), &result, options) ||
        result.empty() || result.size() > input.size() * 4) {
        std::fprintf(stderr, "SHADER-OPT fallback words=%zu\n", input.size());
        return input;
    }
    spvtools::SpirvTools validator(SPV_ENV_VULKAN_1_0);
    if (!validator.Validate(result)) {
        std::fprintf(stderr, "SHADER-OPT invalid output; original retained\n");
        return input;
    }
    std::fprintf(stderr, "SHADER-OPT applied loops=%u before=%zu after=%zu\n",
                 loops, input.size(), result.size());
    return result;
#else
    return input;
#endif
}

} // namespace nwii::runtime::spirvopt
