#pragma once

#include <cstdint>
#include <vector>

namespace nwii::runtime::spirvopt {

// Optional SPIRV-Tools support. No profile enables NWIIU_SHADER_OPTIMIZE yet.
bool available();
bool enabled();

// Run after the pipeline's depth/alpha specialization. On malformed input,
// unavailable tooling or failed validation, retain the original module.
std::vector<uint32_t> optimize_fragment(const std::vector<uint32_t>& input);

// csshaderlist S3: optimize_fragment calls so far (process-wide; logged on the
// SHADER-PREWARM line so a warm prewarm proves the optimizer was skipped).
uint64_t runs();

} // namespace nwii::runtime::spirvopt
