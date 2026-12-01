#include "runtime/shader_optimizer.h"
#include "test_support.h"

#include <shaderc/shaderc.hpp>
#include <algorithm>
#include <array>

using namespace nwii::runtime;

namespace {
std::vector<uint32_t> compile(const char* source) {
    shaderc::Compiler compiler;
    const auto result = compiler.CompileGlslToSpv(source, shaderc_fragment_shader,
                                                 "shader-optimizer-test");
    test::require(result.GetCompilationStatus() == shaderc_compilation_status_success,
                  result.GetErrorMessage());
    return {result.cbegin(), result.cend()};
}

// Compare resource/spec decorations without relying on IDs that optimization
// may renumber. OpDecorate=71, SpecId=1, Binding=33, DescriptorSet=34.
std::vector<std::array<uint32_t, 2>> decorations(const std::vector<uint32_t>& s) {
    std::vector<std::array<uint32_t, 2>> result;
    for (size_t at = 5; at < s.size();) {
        const auto count = s[at] >> 16;
        test::require(count != 0 && count <= s.size() - at,
                      "optimized instructions stay inside the SPIR-V module");
        if ((s[at] & 0xFFFFu) == 71 && count == 4 &&
            (s[at + 2] == 1 || s[at + 2] == 33 || s[at + 2] == 34)) {
            result.push_back({s[at + 2], s[at + 3]});
        }
        at += count;
    }
    std::sort(result.begin(), result.end());
    return result;
}
} // namespace

int main() {
    for (const auto& bad : std::vector<std::vector<uint32_t>>{
             {}, {0, 0, 0, 0, 0},
             {0x07230203, 0x10000, 0, 1, 0, 0},
             {0x07230203, 0x10000, 0, 1, 0, 0xFFFF0001}}) {
        test::require(spirvopt::optimize_fragment(bad) == bad,
                      "malformed optimizer input is retained without a crash");
    }
    const auto input = compile(R"(#version 450
layout(location=0) out vec4 color;
layout(set=3,binding=0) uniform PS { vec4 color; } p;
layout(constant_id=17) const bool use_color = true;
void main() {
    vec4 R[128];
    for (int i=0; i<128; ++i) R[i] = vec4(0.0);
    R[2] = p.color;
    color = use_color ? R[2] + R[127] : vec4(0.5);
}
)");
    const auto optimized = spirvopt::optimize_fragment(input);
    test::require(decorations(input) == decorations(optimized),
                  "optimization preserves resource bindings and specialization IDs");
    if (spirvopt::available()) {
        test::require(optimized.size() < input.size(),
                      "register initialization is simplified by the optimizer");
        test::require(spirvopt::optimize_fragment(input) == optimized,
                      "same shader optimization produces deterministic cache content");
    } else {
        test::require(optimized == input,
                      "build without SPIRV-Tools preserves original shaders");
    }
    std::puts("PASS: shader optimization bounds, specialization and fallback");
}
