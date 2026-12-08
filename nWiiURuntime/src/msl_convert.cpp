#include "runtime/msl_convert.h"

#include "nwiiu/analyzer/hash.h"

#include <spirv_cross_c.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <utility>
#include <vector>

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

bool fragdepth_is_fragcoord_z_only(const std::vector<uint32_t>& spirv) {
    // SPIR-V opcodes / enums used here.
    constexpr uint32_t kOpDecorate = 71, kOpConstant = 43, kOpAccessChain = 65,
                       kOpLoad = 61, kOpStore = 62, kDecBuiltIn = 11,
                       kBuiltInFragCoord = 15, kBuiltInFragDepth = 22;
    if (spirv.size() < 5) return false;
    uint32_t frag_depth = 0, frag_coord = 0;
    std::vector<std::pair<uint32_t, uint32_t>> constants;      // id, value
    std::vector<std::array<uint32_t, 3>> chains;               // id, base, index id
    std::vector<std::pair<uint32_t, uint32_t>> loads;          // id, pointer
    std::vector<std::pair<uint32_t, uint32_t>> stores;         // pointer, value
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t words = spirv[i] >> 16, op = spirv[i] & 0xFFFFu;
        if (words == 0 || i + words > spirv.size()) return false;
        const uint32_t* w = &spirv[i];
        if (op == kOpDecorate && words >= 4 && w[2] == kDecBuiltIn) {
            if (w[3] == kBuiltInFragDepth) frag_depth = w[1];
            if (w[3] == kBuiltInFragCoord) frag_coord = w[1];
        } else if (op == kOpConstant && words == 4) {
            constants.push_back({w[2], w[3]});
        } else if (op == kOpAccessChain && words == 5) {
            chains.push_back({w[2], w[3], w[4]});
        } else if (op == kOpLoad && words >= 4) {
            loads.push_back({w[2], w[3]});
        } else if (op == kOpStore && words >= 3) {
            stores.push_back({w[1], w[2]});
        }
        i += words;
    }
    if (frag_depth == 0) return false;
    bool any = false;
    for (const auto& [ptr, value] : stores) {
        if (ptr != frag_depth) continue;
        any = true;
        const std::pair<uint32_t, uint32_t>* ld = nullptr;
        for (const auto& l : loads)
            if (l.first == value) ld = &l;
        if (ld == nullptr || frag_coord == 0) return false;
        const std::array<uint32_t, 3>* ch = nullptr;
        for (const auto& c : chains)
            if (c[0] == ld->second) ch = &c;
        if (ch == nullptr || (*ch)[1] != frag_coord) return false;
        const std::pair<uint32_t, uint32_t>* k = nullptr;
        for (const auto& c : constants)
            if (c.first == (*ch)[2]) k = &c;
        if (k == nullptr || k->second != 2) return false;
    }
    return any;
}

std::vector<uint32_t> strip_injected_fragdepth(const std::vector<uint32_t>& spirv) {
    if (!fragdepth_is_fragcoord_z_only(spirv)) return spirv;
    constexpr uint32_t kOpName = 5, kOpEntryPoint = 15, kOpExecutionMode = 16,
                       kOpDecorate = 71, kOpVariable = 59, kOpStore = 62,
                       kDecBuiltIn = 11, kBuiltInFragDepth = 22,
                       kModeDepthReplacing = 12;
    uint32_t fd = 0;
    for (size_t i = 5; i < spirv.size(); i += spirv[i] >> 16) {
        const uint32_t* w = &spirv[i];
        if ((w[0] & 0xFFFFu) == kOpDecorate && (w[0] >> 16) >= 4 &&
            w[2] == kDecBuiltIn && w[3] == kBuiltInFragDepth)
            fd = w[1];
    }
    std::vector<uint32_t> out(spirv.begin(), spirv.begin() + 5);
    out.reserve(spirv.size());
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t words = spirv[i] >> 16, op = spirv[i] & 0xFFFFu;
        const uint32_t* w = &spirv[i];
        i += words;
        if ((op == kOpName || op == kOpDecorate || op == kOpStore) && w[1] == fd) continue;
        if (op == kOpVariable && w[2] == fd) continue;
        if (op == kOpExecutionMode && words >= 3 && w[2] == kModeDepthReplacing) continue;
        if (op == kOpEntryPoint) {
            // operands: model, id, literal name (nul-padded words), interface ids
            size_t n = 3;
            while (n < words) {  // the name ends in the word holding its nul byte
                const uint32_t x = w[n++];
                if ((x & 0xFFu) == 0 || (x & 0xFF00u) == 0 || (x & 0xFF0000u) == 0 ||
                    (x & 0xFF000000u) == 0)
                    break;
            }
            std::vector<uint32_t> ep(w, w + n);
            for (size_t k = n; k < words; ++k)
                if (w[k] != fd) ep.push_back(w[k]);
            ep[0] = (static_cast<uint32_t>(ep.size()) << 16) | op;
            out.insert(out.end(), ep.begin(), ep.end());
            continue;
        }
        out.insert(out.end(), w, w + words);
    }
    return out;
}

std::vector<uint32_t> fold_alpha_test_off(const std::vector<uint32_t>& spirv,
                                          uint32_t spec_id) {
    return fold_alpha_test(spirv, false, spec_id);
}

std::vector<uint32_t> fold_alpha_test(const std::vector<uint32_t>& spirv, bool on,
                                      uint32_t spec_id) {
    constexpr uint32_t kOpDecorate = 71, kOpSpecConstantTrue = 48,
                       kOpConstantTrue = 41, kOpConstantFalse = 42, kDecSpecId = 1;
    if (spirv.size() < 5) return spirv;
    uint32_t target = 0;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t n = spirv[i] >> 16;
        if (n == 0 || i + n > spirv.size()) return spirv;
        if ((spirv[i] & 0xFFFFu) == kOpDecorate && n == 4 && spirv[i + 2] == kDecSpecId &&
            spirv[i + 3] == spec_id)
            target = spirv[i + 1];
        i += n;
    }
    if (target == 0) return spirv;
    std::vector<uint32_t> out(spirv.begin(), spirv.begin() + 5);
    bool folded = false;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t n = spirv[i] >> 16, op = spirv[i] & 0xFFFFu;
        const uint32_t* w = &spirv[i];
        i += n;
        if (op == kOpDecorate && n == 4 && w[1] == target && w[2] == kDecSpecId) continue;
        if (op == kOpSpecConstantTrue && n == 3 && w[2] == target) {
            out.push_back((3u << 16) | (on ? kOpConstantTrue : kOpConstantFalse));
            out.push_back(w[1]);
            out.push_back(w[2]);
            folded = true;
            continue;
        }
        out.insert(out.end(), w, w + n);
    }
    return folded ? out : spirv;
}

bool keep_frag_depth(bool has_depth_target, bool injected_only, bool depth_test,
                     uint32_t latte_depth_func, bool depth_write, bool need_write,
                     bool color_write, int color_mode) {
    if (!has_depth_target) return false;
    if (!injected_only) return true;
    if (need_write && !depth_write) return false;
    if (color_mode == 1 && !color_write) return false;
    if (color_mode == 2 && color_write) return false;
    return depth_test && (latte_depth_func == 2 || latte_depth_func == 3);
}

std::string with_safe_math(std::string msl, bool enabled) {
    if (!enabled) return msl;
    return std::string(kSafeMathPrologue) + msl;
}

std::optional<std::string> specialize_vertex_registers(std::string_view source) {
    // Exact converted MSL fingerprints from the validated depth and material
    // vertex stages. Recheck when the translator or its math options change.
    if (source.size() != 11853 && source.size() != 27622) return std::nullopt;
    const auto digest = nwiiu::analyzer::sha256(
        {reinterpret_cast<const uint8_t*>(source.data()), source.size()});
    if (digest != "ff0d08e42f56fdc760b46eee0ee994985c9116d62e8d360035eebd1e17c77caa" &&
        digest != "17862b346bcb7ec9383e03641d16a9467bff810898c69ce8f68876f561a0820b") {
        return std::nullopt;
    }

    constexpr std::string_view initialization =
        "    spvUnsafeArray<float4, 128> R;\n"
        "    for (int i = 0; i < 128; i++)\n"
        "    {\n"
        "        R[i] = float4(0.0);\n"
        "    }\n";
    const size_t initialization_at = source.find(initialization);
    if (initialization_at == std::string_view::npos) return std::nullopt;
    auto tail = source.substr(initialization_at + initialization.size());
    std::array<bool, 128> referenced{};
    std::string rewritten;
    rewritten.reserve(tail.size());
    for (size_t at; (at = tail.find("R[")) != std::string_view::npos;) {
        const auto end = tail.find(']', at + 2);
        if (end == std::string_view::npos) return std::nullopt;
        unsigned index = 0;
        const auto digits = tail.substr(at + 2, end - at - 2);
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), index);
        if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size() ||
            index >= referenced.size()) return std::nullopt;
        referenced[index] = true;
        rewritten.append(tail.substr(0, at));
        rewritten += "guest_r" + std::to_string(index);
        tail.remove_prefix(end + 1);
    }
    rewritten.append(tail);

    std::string result(source.substr(0, initialization_at));
    result.reserve(source.size());
    for (size_t index = 0; index < referenced.size(); ++index) {
        if (referenced[index])
            result += "    float4 guest_r" + std::to_string(index) + " = float4(0.0);\n";
    }
    result += rewritten;
    return result;
}

// csgpu NWIIU_MSL_SCALAR_REGS: the generic form of the rewrite above. The
// translator declares `vec4 R[128]` and zeroes it in a loop; SPIRV-Cross keeps
// that as a 2 KB local array that the Metal compiler does not promote to
// registers. When every use of `R` is a constant index, each referenced
// register becomes its own float4 (zeroed like before); unreferenced
// registers are never read, so the result is the same program. Any other use
// of the identifier `R` (dynamic index, whole-array use) keeps the source.
static bool msl_ident_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

std::optional<std::string> scalarize_registers(std::string_view source) {
    constexpr std::string_view initialization =
        "    spvUnsafeArray<float4, 128> R;\n"
        "    for (int i = 0; i < 128; i++)\n"
        "    {\n"
        "        R[i] = float4(0.0);\n"
        "    }\n";
    const size_t initialization_at = source.find(initialization);
    if (initialization_at == std::string_view::npos) return std::nullopt;
    if (source.find(initialization, initialization_at + 1) != std::string_view::npos)
        return std::nullopt;  // two register files (helper function): leave it
    // `R` before the declaration (a helper using its own R) also disables it
    const std::string_view head = source.substr(0, initialization_at);
    for (size_t i = 0; i < head.size(); ++i)
        if (head[i] == 'R' && (i == 0 || !msl_ident_char(head[i - 1])) &&
            (i + 1 >= head.size() || !msl_ident_char(head[i + 1])))
            return std::nullopt;
    const std::string_view tail = source.substr(initialization_at + initialization.size());
    std::array<bool, 128> referenced{};
    std::string rewritten;
    rewritten.reserve(tail.size() + tail.size() / 8);
    size_t copied = 0;
    for (size_t i = 0; i < tail.size(); ++i) {
        if (tail[i] != 'R' || (i > 0 && msl_ident_char(tail[i - 1])) ||
            (i + 1 < tail.size() && msl_ident_char(tail[i + 1])))
            continue;
        // a standalone R: only R[<decimal>] is accepted
        if (i + 1 >= tail.size() || tail[i + 1] != '[') return std::nullopt;
        const size_t end = tail.find(']', i + 2);
        if (end == std::string_view::npos) return std::nullopt;
        unsigned index = 0;
        const auto digits = tail.substr(i + 2, end - i - 2);
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), index);
        if (digits.empty() || parsed.ec != std::errc{} ||
            parsed.ptr != digits.data() + digits.size() || index >= referenced.size())
            return std::nullopt;
        referenced[index] = true;
        rewritten.append(tail.substr(copied, i - copied));
        rewritten += "guest_r" + std::to_string(index);
        copied = end + 1;
        i = end;
    }
    rewritten.append(tail.substr(copied));
    std::string result(head);
    result.reserve(source.size() + 64);
    for (size_t index = 0; index < referenced.size(); ++index) {
        if (referenced[index])
            result += "    float4 guest_r" + std::to_string(index) + " = float4(0.0);\n";
    }
    result += rewritten;
    return result;
}

bool scalar_regs_enabled() {
    // Read once: only the NWIIU_PROFILE constructor (gx2_runtime.cpp) sets it, before any read.
    static const bool on = [] {
        const char* v = std::getenv("NWIIU_MSL_SCALAR_REGS");
        return v != nullptr && v[0] == '1' && v[1] == '\0';
    }();
    return on;
}

uint64_t msl_source_hash(std::string_view source) { return fnv(source.data(), source.size()); }

std::vector<uint64_t> parse_hash_list(std::string_view text) {
    const auto sep = [](char c) { return c == ',' || c == ' ' || c == ':' || c == '\n' || c == '\t'; };
    std::vector<uint64_t> out;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && sep(text[i])) ++i;
        size_t j = i;
        while (j < text.size() && !sep(text[j])) ++j;
        std::string_view tok = text.substr(i, j - i);
        i = j;
        if (tok.size() > 2 && tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X')) tok.remove_prefix(2);
        if (tok.empty()) continue;
        uint64_t v = 0;
        const auto r = std::from_chars(tok.data(), tok.data() + tok.size(), v, 16);
        if (r.ec == std::errc{} && r.ptr == tok.data() + tok.size()) out.push_back(v);
    }
    return out;
}

ScalarRegsFilter parse_scalar_regs_filter(const char* only, const char* skip, const char* slice) {
    ScalarRegsFilter f;
    if (only != nullptr && only[0] != '\0') {
        f.has_only = true;
        f.only = parse_hash_list(only);
    }
    if (skip != nullptr) f.skip = parse_hash_list(skip);
    if (slice != nullptr) {
        const std::string_view s(slice);
        const size_t slash = s.find('/');
        if (slash != std::string_view::npos) {
            uint64_t n = 0, k = 0;
            const auto a = std::from_chars(s.data(), s.data() + slash, n);
            const auto b = std::from_chars(s.data() + slash + 1, s.data() + s.size(), k);
            if (a.ec == std::errc{} && b.ec == std::errc{} && a.ptr == s.data() + slash &&
                b.ptr == s.data() + s.size() && k > 0 && n < k) {
                f.slice_k = k;
                f.slice_n = n;
            }
        }
    }
    return f;
}

bool scalar_regs_allowed(const ScalarRegsFilter& f, uint64_t hash) {
    if (f.has_only && std::find(f.only.begin(), f.only.end(), hash) == f.only.end()) return false;
    if (std::find(f.skip.begin(), f.skip.end(), hash) != f.skip.end()) return false;
    if (f.slice_k != 0 && hash % f.slice_k != f.slice_n) return false;
    return true;
}

std::optional<std::string> msl_override(std::string_view source) {
    static const char* dir = std::getenv("NWIIU_MSL_OVERRIDE_DIR");
    if (dir == nullptr || dir[0] == '\0') return std::nullopt;
    const auto path = std::filesystem::path(dir) / (hex64(msl_source_hash(source)) + ".msl");
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::fprintf(stderr, "[MSL-OVERRIDE] %s\n", path.filename().string().c_str());
    return text;
}

bool scalar_regs_required(uint64_t hash) {
    return std::find(kScalarRegsRequired.begin(), kScalarRegsRequired.end(), hash) !=
           kScalarRegsRequired.end();
}

bool scalar_regs_apply(bool enabled, const ScalarRegsFilter& filter, uint64_t hash) {
    return (enabled || scalar_regs_required(hash)) && scalar_regs_allowed(filter, hash);
}

namespace {
const ScalarRegsFilter& env_scalar_regs_filter() {
    static const ScalarRegsFilter filter = parse_scalar_regs_filter(
        std::getenv("NWIIU_MSL_SCALAR_REGS_ONLY"), std::getenv("NWIIU_MSL_SCALAR_REGS_SKIP"),
        std::getenv("NWIIU_MSL_SCALAR_REGS_SLICE"));
    return filter;
}
bool env_scalar_regs_log() {
    static const bool log = [] {
        const char* v = std::getenv("NWIIU_MSL_SCALAR_REGS_LOG");
        return v != nullptr && v[0] == '1';
    }();
    return log;
}

std::optional<std::string> scalarize_with(std::string_view source, bool enabled, const ScalarRegsFilter& filter,
                                          const char* stage_name, bool log) {
    const uint64_t hash = msl_source_hash(source);
    const bool apply = scalar_regs_apply(enabled, filter, hash);
    std::optional<std::string> out;
    if (apply) out = scalarize_registers(source);
    if (log)
        std::fprintf(stderr, "[SCALAR-REGS] %s %s %s%s\n", stage_name != nullptr ? stage_name : "?",
                     hex64(hash).c_str(), !apply ? "filtered" : (out ? "rewritten" : "kept"),
                     scalar_regs_required(hash) ? " required" : "");
    return out;
}
}  // namespace

std::optional<std::string> scalarize_registers_filtered(std::string_view source,
                                                        const char* stage_name) {
    return scalarize_with(source, scalar_regs_enabled(), env_scalar_regs_filter(), stage_name,
                          env_scalar_regs_log());
}

bool color_splash_terrain_shadow_fragment(uint64_t hash) {
    // On Metal the terrain self-shadows in broad stippled bands. Bias only
    // the two R32F shadow maps of the verified terrain fragment variants.
    // The tolerance keeps the fence, raised paper, and character shadows
    // seen in the matching Ruddy Road reference. Match both optimized and
    // unoptimized MSL.
    constexpr std::array<uint64_t, 16> terrain_fragments = {
        0x049e5a7fd58aea8eull, 0x1c817fcb029212a8ull, 0x3fee200a68d2f678ull,
        0x52b2e57f69381bd1ull, 0x9323af2691767a52ull, 0x9ee743c1566bafd4ull,
        0xa14a07cdee40e277ull, 0xaaed2c0961c14c96ull, 0xb8e4828fa56e89a5ull,
        0xb9b100de5c76013eull, 0xd639066474ba6afbull, 0xdafe59f4c7ffcda7ull,
        0xe99bcad420b2650cull, 0xeed8e99961225662ull, 0xfbaa3decbfddc1eeull,
        0xffe798699a7eceecull,
    };
    return std::ranges::find(terrain_fragments, hash) != terrain_fragments.end();
}

std::string bias_terrain_shadow_gathers(std::string source) {
    if (source.find("tex11.gather(") == std::string::npos) return source;
    constexpr std::string_view tolerance = " + float4(0.00025)";
    for (const char* gather : {"tex10.gather(", "tex11.gather("}) {
        size_t pos = 0;
        while ((pos = source.find(gather, pos)) != std::string::npos) {
            const auto end = source.find(';', pos);
            if (end == std::string::npos) return source;
            source.insert(end, tolerance);
            pos = end + tolerance.size() + 1;
        }
    }
    return source;
}

std::string metal_text_passes_with(std::string text, bool scalar_enabled, const ScalarRegsFilter& filter,
                                   const char* salt, const char* stage_name, bool log,
                                   const std::function<bool(uint64_t)>& terrain_fragment) {
    bool terrain = false;
    if (auto o = msl_override(text)) {
        text = std::move(*o);
    } else if (stage_name != nullptr && std::strcmp(stage_name, "ps") == 0 &&
               text.find("tex11.gather(") != std::string::npos) {
        // matched on the converted text, as upstream listed it (before the register rewrite)
        terrain = terrain_fragment && terrain_fragment(msl_source_hash(text));
    }
    if (auto r = scalarize_with(text, scalar_enabled, filter, stage_name, log)) text = std::move(*r);
    // pm33: after the register rewrite, whose required list / ONLY / SKIP / SLICE match the
    // hash of the unbiased text (upstream biased first, which hid shader 3fee200a68d2f678 from
    // the required list in profiles without NWIIU_MSL_SCALAR_REGS=1)
    if (terrain) text = bias_terrain_shadow_gathers(std::move(text));
    apply_cold_salt(text, salt);  // last: never part of a hash a filter or the required list matches
    return text;
}

std::string metal_text_passes(std::string text, bool scalar_enabled, const ScalarRegsFilter& filter,
                              const char* salt, const char* stage_name, bool log) {
    return metal_text_passes_with(std::move(text), scalar_enabled, filter, salt, stage_name, log,
                                  color_splash_terrain_shadow_fragment);
}

std::string metal_text_passes_env(std::string text, const char* stage_name, bool salt) {
    return metal_text_passes(std::move(text), scalar_regs_enabled(), env_scalar_regs_filter(),
                             salt ? cold_salt() : nullptr, stage_name, env_scalar_regs_log());
}

std::optional<std::string> prepare_vertex_registers_with(std::string_view source,
                                                         bool specialize_enabled,
                                                         bool hash_validated, bool filter_allows,
                                                         const RegsRewriter& specialize,
                                                         const RegsRewriter& scalarize,
                                                         VertexRegsPath* path) {
    if (specialize_enabled && hash_validated && filter_allows) {
        if (auto out = specialize(source)) {
            if (path != nullptr) *path = VertexRegsPath::specialized;
            return out;
        }
    }
    auto out = scalarize(source);
    if (path != nullptr) *path = out ? VertexRegsPath::scalar : VertexRegsPath::array;
    return out;
}

std::string metal_vertex_text_passes_env(std::string text, bool specialize_enabled,
                                         bool hash_validated, std::optional<std::string>* specialized,
                                         VertexRegsPath* path) {
    if (auto o = msl_override(text)) text = std::move(*o);
    const ScalarRegsFilter& filter = env_scalar_regs_filter();
    const bool log = env_scalar_regs_log();
    const uint64_t hash = msl_source_hash(text);
    VertexRegsPath local = VertexRegsPath::array;
    auto out = prepare_vertex_registers_with(
        text, specialize_enabled, hash_validated, scalar_regs_allowed(filter, hash),
        [](std::string_view s) { return specialize_vertex_registers(s); },
        [&](std::string_view s) {
            return scalarize_with(s, scalar_regs_enabled(), filter, "vs", log);
        },
        &local);
    if (path != nullptr) *path = local;
    if (local == VertexRegsPath::specialized) {
        if (log) std::fprintf(stderr, "[SCALAR-REGS] vs %s specialized\n", hex64(hash).c_str());
        if (specialized != nullptr) *specialized = std::move(out);
        return text;
    }
    return out ? std::move(*out) : std::move(text);
}

ColorSplashCardFragment color_splash_card_fragment(const std::vector<uint32_t>& spirv) {
    uint64_t expected = 0;
    ColorSplashCardFragment card;
    switch (spirv.size()) {
        case 32199:
            expected = 0x08691388cda9cc57ull;
            card = ColorSplashCardFragment::gamepad;
            break;
        case 65554:
            expected = 0x07aaf68e971b5780ull;
            card = ColorSplashCardFragment::tv;
            break;
        default: return ColorSplashCardFragment::none;
    }
    if (fnv(spirv.data(), spirv.size() * sizeof(uint32_t)) != expected) {
        return ColorSplashCardFragment::none;
    }
    return card;
}

std::string with_incoming_fragment_depth(std::string source, bool tolerate_prepass) {
    constexpr std::string_view output_init = "main0_out out = {};";
    const auto output = source.find('{', source.find("struct main0_out"));
    const auto input = source.find('{', source.find("struct main0_in"));
    const auto init = source.find(output_init, source.find("fragment main0_out main0("));
    if (output == std::string::npos || input == std::string::npos ||
        init == std::string::npos || source.find("[[position]]") != std::string::npos ||
        source.find("[[depth(") != std::string::npos) {
        return source;
    }
    const char* depth_assignment = tolerate_prepass
        ? "\n    const uint card_z = as_type<uint>(in.cardPosition.z);"
          "\n    out.cardDepth = as_type<float>(card_z - min(card_z, 16u));"
        : "\n    out.cardDepth = in.cardPosition.z;";
    source.insert(init + output_init.size(), depth_assignment);
    source.insert(input + 1, "\n    float4 cardPosition [[position]];");
    source.insert(output + 1, "\n    float cardDepth [[depth(any)]];");
    return source;
}

std::string bias_paper_fragment_depth(std::string source) {
    constexpr std::string_view incoming_depth = "out.gl_FragDepth = gl_FragCoord.z;";
    const auto assignment = source.find(incoming_depth);
    if (assignment == std::string::npos ||
        source.find("outColor4 [[color(4)]]") == std::string::npos) {
        return source;
    }
    // Allow the paper G-buffer draw to pass its own depth pre-pass when
    // Metal's interpolated depth differs slightly. Saturate at zero.
    source.replace(assignment, incoming_depth.size(),
                   "const uint paper_depth_bits = as_type<uint>(gl_FragCoord.z);\n"
                   "    out.gl_FragDepth = as_type<float>(paper_depth_bits - min(paper_depth_bits, 16u));");
    return source;
}

std::string spirv_to_msl(const std::vector<uint32_t>& spirv, Stage stage,
                         uint32_t sampler_count, bool frag_depth) {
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
    if (!frag_depth) {
        spvc_compiler_options_set_bool(
            opts, SPVC_COMPILER_OPTION_MSL_ENABLE_FRAG_DEPTH_BUILTIN, SPVC_FALSE);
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
                      uint32_t sampler_count, Backend backend, bool frag_depth) {
    uint64_t h = fnv(spirv.data(), spirv.size() * sizeof(uint32_t));
    const uint32_t meta[4] = {static_cast<uint32_t>(stage), sampler_count,
                              static_cast<uint32_t>(backend),
                              kConverterVersion + (safe_math_enabled() ? 0x10000u : 0u) +
                                  (static_cast<uint32_t>(pos_invariant_mode()) << 17) +
                                  (frag_depth ? 0u : 0x100000u)};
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
                           uint32_t sampler_count, bool frag_depth) {
    if (dir.empty()) return spirv_to_msl(spirv, stage, sampler_count, frag_depth);
    const auto key = cache_key(spirv, stage, sampler_count, Backend::metal, frag_depth);
    if (auto hit = load_cached(dir, key)) return *hit;
    auto text = spirv_to_msl(spirv, stage, sampler_count, frag_depth);
    store_cached(dir, key, text);
    return text;
}

void apply_cold_salt(std::string& msl_text, const char* salt) {
    if (salt == nullptr || salt[0] == '\0') return;
    msl_text += "\n// nwiiu-metal-cold ";
    msl_text += salt;
    msl_text += '\n';
}

const char* cold_salt() {
    static const char* salt = [] {
        const char* v = std::getenv("NWIIU_METAL_COLD_SALT");
        return v != nullptr && v[0] != '\0' ? v : nullptr;
    }();
    return salt;
}

bool opt_cache_enabled() {
    static const bool on = [] {
        const char* v = std::getenv("NWIIU_SHADER_OPT_CACHE");
        return v != nullptr && v[0] == '1';
    }();
    return on;
}

std::string opt_cache_key(const std::vector<uint32_t>& pre_opt_spirv, Stage stage,
                          uint32_t sampler_count, bool frag_depth) {
    // The plain key of the input plus an optimizer salt: an optimized entry can
    // never alias the unoptimized one of the same SPIR-V.
    const std::string base =
        cache_key(pre_opt_spirv, stage, sampler_count, Backend::metal, frag_depth);
    const uint32_t salt[2] = {0x4F505430u /* 'OPT0' */, kOptimizerVersion};
    return base + "-o" + hex64(fnv(salt, sizeof salt, fnv(base.data(), base.size())));
}

std::string convert_cached_optimized(const std::filesystem::path& dir,
                                     const std::vector<uint32_t>& pre_opt_spirv,
                                     Stage stage, uint32_t sampler_count,
                                     bool frag_depth, OptimizeFn optimize,
                                     bool* optimized) {
    if (optimized != nullptr) *optimized = false;
    std::string key;
    if (!dir.empty()) {
        key = opt_cache_key(pre_opt_spirv, stage, sampler_count, frag_depth);
        if (auto hit = load_cached(dir, key)) return *hit;
    }
    std::vector<uint32_t> opt = optimize != nullptr ? optimize(pre_opt_spirv) : pre_opt_spirv;
    if (optimized != nullptr) *optimized = optimize != nullptr;
    auto text = spirv_to_msl(opt, stage, sampler_count, frag_depth);
    if (!dir.empty()) store_cached(dir, key, text);
    return text;
}

}  // namespace nwii::runtime::msl
