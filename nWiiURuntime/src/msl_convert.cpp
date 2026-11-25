#include "runtime/msl_convert.h"

#include <spirv_cross_c.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace nwii::runtime::msl {

namespace {
uint64_t fnv(const void* data, size_t size, uint64_t h = 14695981039346656037ull) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        h = (h ^ p[i]) * 1099511628211ull;
    }
    return h;
}
std::string hex64(uint64_t v) {
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v));
    return buf;
}
constexpr char kMagic[8] = {'N', 'W', 'M', 'S', 'L', '0', '0', '1'};

struct Ctx {
    spvc_context ctx{};
    Ctx() { spvc_context_create(&ctx); }
    ~Ctx() { spvc_context_destroy(ctx); }
};
}  // namespace

Backend parse_backend(const char* value) {
    if (value != nullptr && (std::strcmp(value, "metal") == 0 ||
                             std::strcmp(value, "Metal") == 0)) {
        return Backend::metal;
    }
    return Backend::vulkan;
}
Backend selected_backend() {
    return parse_backend(std::getenv("NWIIU_GPU_BACKEND"));
}
const char* backend_name(Backend b) {
    return b == Backend::metal ? "metal" : "vulkan";
}

std::vector<Binding> binding_table(Stage stage, uint32_t sampler_count) {
    std::vector<Binding> t;
    t.push_back({stage == Stage::vertex ? 1u : 3u, 0, true, 0, 0, 0});
    for (uint32_t i = 0; i < sampler_count; ++i) {
        t.push_back({2, i, false, 0, i, i});
    }
    return t;
}

// NWIIU_POS_INVARIANT: 0/unset off, 1 = invariant FP math in every stage (WWHD),
// 2 = invariant FP math in the vertex stage only (position must match between a depth
// pre-pass and the colour pass; fragment shaders keep fast math, ~10% cheaper on PM).
int parse_pos_invariant_mode(const char* v) {
    if (v == nullptr || v[0] == '\0' || v[0] == '0') return 0;
    return v[0] == '2' ? 2 : 1;
}

int pos_invariant_mode() {
    static const int mode = parse_pos_invariant_mode(std::getenv("NWIIU_POS_INVARIANT"));
    return mode;
}

bool invariant_fp_math_for(int mode, Stage stage) {
    return mode == 1 || (mode == 2 && stage == Stage::vertex);
}

bool safe_math_enabled() {
    static const bool on = [] {
        const char* v = std::getenv("NWIIU_MSL_SAFE_MATH");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}

std::string with_safe_math(std::string msl, bool enabled) {
    if (!enabled) return msl;
    return std::string(kSafeMathPrologue) + msl;
}

std::string spirv_to_msl(const std::vector<uint32_t>& spirv, Stage stage,
                         uint32_t sampler_count) {
    Ctx c;
    spvc_parsed_ir ir{};
    if (spvc_context_parse_spirv(c.ctx, spirv.data(), spirv.size(), &ir) !=
        SPVC_SUCCESS) {
        throw std::runtime_error(std::string("spirv-cross parse: ") +
                                 spvc_context_get_last_error_string(c.ctx));
    }
    spvc_compiler comp{};
    if (spvc_context_create_compiler(c.ctx, SPVC_BACKEND_MSL, ir,
                                     SPVC_CAPTURE_MODE_TAKE_OWNERSHIP,
                                     &comp) != SPVC_SUCCESS) {
        throw std::runtime_error(std::string("spirv-cross compiler: ") +
                                 spvc_context_get_last_error_string(c.ctx));
    }
    spvc_compiler_options opts{};
    spvc_compiler_create_compiler_options(comp, &opts);
    spvc_compiler_options_set_uint(opts, SPVC_COMPILER_OPTION_MSL_VERSION,
                                   SPVC_MAKE_MSL_VERSION(2, 1, 0));
    spvc_compiler_options_set_uint(opts, SPVC_COMPILER_OPTION_MSL_PLATFORM,
                                   SPVC_MSL_PLATFORM_MACOS);
    if (invariant_fp_math_for(pos_invariant_mode(), stage)) {
        spvc_compiler_options_set_bool(opts, SPVC_COMPILER_OPTION_MSL_INVARIANT_FP_MATH,
                                       SPVC_TRUE);
    }
    spvc_compiler_install_compiler_options(comp, opts);
    const auto model = stage == Stage::vertex ? SpvExecutionModelVertex
                                              : SpvExecutionModelFragment;
    for (const auto& b : binding_table(stage, sampler_count)) {
        spvc_msl_resource_binding rb;
        spvc_msl_resource_binding_init(&rb);
        rb.stage = model;
        rb.desc_set = b.set;
        rb.binding = b.binding;
        rb.msl_buffer = b.msl_buffer;
        rb.msl_texture = b.msl_texture;
        rb.msl_sampler = b.msl_sampler;
        if (spvc_compiler_msl_add_resource_binding(comp, &rb) != SPVC_SUCCESS) {
            throw std::runtime_error("spirv-cross add binding");
        }
    }
    const char* source = nullptr;
    if (spvc_compiler_compile(comp, &source) != SPVC_SUCCESS) {
        throw std::runtime_error(std::string("spirv-cross compile: ") +
                                 spvc_context_get_last_error_string(c.ctx));
    }
    return with_safe_math(source, safe_math_enabled());
}

std::string cache_key(const std::vector<uint32_t>& spirv, Stage stage,
                      uint32_t sampler_count, Backend backend) {
    uint64_t h = fnv(spirv.data(), spirv.size() * sizeof(uint32_t));
    const uint32_t meta[4] = {static_cast<uint32_t>(stage), sampler_count,
                              static_cast<uint32_t>(backend),
                              kConverterVersion + (safe_math_enabled() ? 0x10000u : 0u) +
                                  (static_cast<uint32_t>(pos_invariant_mode()) << 17)};
    const uint64_t h2 = fnv(meta, sizeof meta, h ^ 0x9e3779b97f4a7c15ull);
    return std::string(backend_name(backend)) + "-" + hex64(h) + hex64(h2);
}

static std::filesystem::path msl_path(const std::filesystem::path& dir,
                                      const std::string& key) {
    return dir / "msl" / (key + ".nwmsl");
}

std::optional<std::string> load_cached(const std::filesystem::path& dir,
                                       const std::string& key) {
    std::ifstream in(msl_path(dir, key), std::ios::binary);
    if (!in) return std::nullopt;
    char magic[8];
    uint64_t sum = 0, size = 0;
    in.read(magic, 8);
    in.read(reinterpret_cast<char*>(&sum), 8);
    in.read(reinterpret_cast<char*>(&size), 8);
    if (!in || std::memcmp(magic, kMagic, 8) != 0 || size > (64u << 20)) {
        return std::nullopt;
    }
    std::string text(size, '\0');
    in.read(text.data(), static_cast<std::streamsize>(size));
    if (!in || fnv(text.data(), text.size()) != sum) return std::nullopt;
    return text;
}

bool store_cached(const std::filesystem::path& dir, const std::string& key,
                  const std::string& msl) {
    std::error_code ec;
    std::filesystem::create_directories(dir / "msl", ec);
    const auto path = msl_path(dir, key);
    auto tmp = path;
    tmp += ".tmp" + std::to_string(reinterpret_cast<uintptr_t>(&ec));
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        const uint64_t sum = fnv(msl.data(), msl.size());
        const uint64_t size = msl.size();
        out.write(kMagic, 8);
        out.write(reinterpret_cast<const char*>(&sum), 8);
        out.write(reinterpret_cast<const char*>(&size), 8);
        out.write(msl.data(), static_cast<std::streamsize>(msl.size()));
        if (!out) return false;
    }
    std::filesystem::rename(tmp, path, ec);
    return !ec;
}

std::string convert_cached(const std::filesystem::path& dir,
                           const std::vector<uint32_t>& spirv, Stage stage,
                           uint32_t sampler_count) {
    if (dir.empty()) return spirv_to_msl(spirv, stage, sampler_count);
    const auto key = cache_key(spirv, stage, sampler_count);
    if (auto hit = load_cached(dir, key)) return *hit;
    auto text = spirv_to_msl(spirv, stage, sampler_count);
    store_cached(dir, key, text);
    return text;
}

}  // namespace nwii::runtime::msl
