#include "runtime/shader_cache.h"
#include "runtime/pipeline_list.h"

#include "runtime/compile_progress.h"

#include <algorithm>
#include <cerrno>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <thread>

#include <fcntl.h>
#include <unistd.h>

#ifndef NWIIU_TRANSLATOR_STAMP
#define NWIIU_TRANSLATOR_STAMP "unstamped"
#endif

namespace nwii::runtime::shcache {

namespace {

constexpr uint32_t kTrMagic = 0x43535754u;   // "TWSC"
constexpr uint32_t kSrcMagic = 0x43535357u;  // "WSSC"
constexpr uint32_t kStMagic = 0x54535357u;   // "WSST"
constexpr uint32_t kPsFullTag = 0x31465350u; // "PSF1": record tail with ps_full + cube
constexpr uint32_t kCubeMagic = 0x4D435357u; // "WSCM": src/ cube-mask sidecar
constexpr uint32_t kJrMagic = 0x524A574Eu;   // "NWJR"
constexpr uint32_t kJr2Magic = 0x324A574Eu;  // "NWJ2" extended records
constexpr size_t kMaxVector = 1u << 26;      // sanity bound for a stored vector

class Writer {
public:
    template <typename T>
    void put(T v) {
        const auto* p = reinterpret_cast<const uint8_t*>(&v);
        out.insert(out.end(), p, p + sizeof(T));
    }
    template <typename T>
    void vec(const std::vector<T>& v) {
        put<uint32_t>(static_cast<uint32_t>(v.size()));
        const auto* p = reinterpret_cast<const uint8_t*>(v.data());
        out.insert(out.end(), p, p + v.size() * sizeof(T));
    }
    void str(const std::string& s) {
        put<uint32_t>(static_cast<uint32_t>(s.size()));
        out.insert(out.end(), s.begin(), s.end());
    }
    std::vector<uint8_t> out;
};

// Bounds checked reader: a failed read poisons it, counts never allocate more
// than the rest of the buffer could hold.
class Reader {
public:
    explicit Reader(std::span<const uint8_t> b) : b_(b) {}
    template <typename T>
    T get() {
        T v{};
        if (failed_ || sizeof(T) > b_.size() - pos_) {
            failed_ = true;
            return v;
        }
        std::memcpy(&v, b_.data() + pos_, sizeof(T));
        pos_ += sizeof(T);
        return v;
    }
    template <typename T>
    bool vec(std::vector<T>& v) {
        const uint32_t n = get<uint32_t>();
        if (failed_ || n > kMaxVector ||
            static_cast<uint64_t>(n) * sizeof(T) > b_.size() - pos_) {
            failed_ = true;
            return false;
        }
        v.resize(n);
        if (n != 0) {
            std::memcpy(v.data(), b_.data() + pos_, n * sizeof(T));
        }
        pos_ += static_cast<size_t>(n) * sizeof(T);
        return true;
    }
    bool str(std::string& s) {
        std::vector<char> tmp;
        if (!vec(tmp)) {
            return false;
        }
        s.assign(tmp.begin(), tmp.end());
        return true;
    }
    bool ok() const { return !failed_; }
    bool at_end() const { return !failed_ && pos_ == b_.size(); }

private:
    std::span<const uint8_t> b_;
    size_t pos_ = 0;
    bool failed_ = false;
};

bool read_file(const std::filesystem::path& p, std::vector<uint8_t>& out) {
    std::ifstream in(p, std::ios::binary | std::ios::ate);
    if (!in) {
        return false;
    }
    const auto size = in.tellg();
    if (size < 0) {
        return false;
    }
    out.resize(static_cast<size_t>(size));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(out.data()), size);
    return static_cast<bool>(in);
}

// tmp + rename: readers never see a half written entry.
bool write_file_atomic(const std::filesystem::path& p,
                       const std::vector<uint8_t>& bytes) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    static std::atomic<uint64_t> counter{0};
    auto tmp = p;
    tmp += ".tmp" + std::to_string(::getpid()) + "_" +
           std::to_string(counter.fetch_add(1));
    bool ok = false;
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (out) {
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
            ok = static_cast<bool>(out.flush());
        }
    }
    if (ok) {
        std::filesystem::rename(tmp, p, ec);
        ok = !ec;
    }
    if (!ok) {
        std::filesystem::remove(tmp, ec);  // a failed write (full disk) leaves no partial temp file
    }
    return ok;
}

// File = magic, format, key, payload size, payload checksum, payload.
std::vector<uint8_t> wrap(uint32_t magic, const ShaderKey& key,
                          const std::vector<uint8_t>& payload) {
    Writer w;
    w.put<uint32_t>(magic);
    w.put<uint32_t>(kFormatVersion);
    w.put<uint64_t>(key.lo);
    w.put<uint64_t>(key.hi);
    w.put<uint64_t>(payload.size());
    w.put<uint64_t>(fnv64(payload.data(), payload.size()));
    w.out.insert(w.out.end(), payload.begin(), payload.end());
    return std::move(w.out);
}

bool unwrap(uint32_t magic, const ShaderKey& key,
            const std::vector<uint8_t>& file, std::span<const uint8_t>& payload) {
    constexpr size_t kHeader = 4 + 4 + 8 + 8 + 8 + 8;
    if (file.size() < kHeader) {
        return false;
    }
    Reader r(file);
    if (r.get<uint32_t>() != magic || r.get<uint32_t>() != kFormatVersion) {
        return false;
    }
    const uint64_t lo = r.get<uint64_t>(), hi = r.get<uint64_t>();
    const uint64_t size = r.get<uint64_t>(), sum = r.get<uint64_t>();
    if (lo != key.lo || hi != key.hi || size != file.size() - kHeader) {
        return false;
    }
    payload = std::span<const uint8_t>(file).subspan(kHeader);
    return fnv64(payload.data(), payload.size()) == sum;
}

unsigned default_threads() {
    return prewarm_thread_count(std::getenv("NWIIU_SHADER_PREWARM_THREADS"),
                                std::thread::hardware_concurrency());
}

std::vector<uint8_t> record_bytes(const PipelineRecord& r) {
    Writer w;
    w.put<uint64_t>(r.key.lo);
    w.put<uint64_t>(r.key.hi);
    w.put<uint64_t>(r.pipeline_hash);
    w.put<uint32_t>(r.blend_word);
    w.put<uint32_t>(static_cast<uint32_t>(r.streams.size()));
    for (const auto& s : r.streams) {
        w.put<uint32_t>(s.location);
        w.put<uint32_t>(s.format);
        w.put<uint32_t>(s.pitch);
    }
    return std::move(w.out);
}

bool parse_record(std::span<const uint8_t> bytes, PipelineRecord& r) {
    Reader rd(bytes);
    r.key.lo = rd.get<uint64_t>();
    r.key.hi = rd.get<uint64_t>();
    r.pipeline_hash = rd.get<uint64_t>();
    r.blend_word = rd.get<uint32_t>();
    const uint32_t n = rd.get<uint32_t>();
    if (!rd.ok() || n > 64) {
        return false;
    }
    r.streams.resize(n);
    for (auto& s : r.streams) {
        s.location = rd.get<uint32_t>();
        s.format = rd.get<uint32_t>();
        s.pitch = rd.get<uint32_t>();
    }
    return rd.at_end();
}

}  // namespace

std::string ShaderKey::hex() const {
    char buf[40];
    std::snprintf(buf, sizeof buf, "%016llx%016llx",
                  static_cast<unsigned long long>(hi),
                  static_cast<unsigned long long>(lo));
    return buf;
}

uint64_t fnv64(const void* data, size_t size, uint64_t seed) {
    uint64_t h = seed;
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

ShaderSource ShaderSource::from(const LatteShaderInput& in) {
    ShaderSource s;
    s.vs_regs.assign(in.vs_regs.begin(), in.vs_regs.end());
    s.ps_regs.assign(in.ps_regs.begin(), in.ps_regs.end());
    s.vs_program.assign(in.vs_program.begin(), in.vs_program.end());
    s.ps_program.assign(in.ps_program.begin(), in.ps_program.end());
    s.fetch_program.assign(in.fetch_program.begin(), in.fetch_program.end());
    s.ps_cube_mask = in.ps_cube_mask;
    s.has_cube = true;
    return s;
}

LatteShaderInput ShaderSource::input() const {
    return LatteShaderInput{vs_regs, vs_program, ps_regs, ps_program,
                            fetch_program, ps_cube_mask};
}

ShaderKey content_key(const LatteShaderInput& in, std::string_view stamp) {
    uint64_t a = 14695981039346656037ull;
    uint64_t b = 0x84222325CBF29CE4ull;  // second lane, different basis
    const auto feed = [&](const void* data, size_t size) {
        a = fnv64(data, size, a);
        const auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) {
            b ^= p[i];
            b *= 0x9E3779B185EBCA87ull;
            b ^= b >> 29;
        }
    };
    const auto field = [&](const void* data, size_t size) {
        const uint64_t n = size;  // length prefix: field boundaries matter
        feed(&n, sizeof n);
        feed(data, size);
    };
    const uint32_t format = kFormatVersion;
    feed(&format, sizeof format);
    field(stamp.data(), stamp.size());
    // debug switches that change the emitted shader
    for (const char* name : {"NWIIU_GPU_DEBUG_SOLID", "NWIIU_GPU_DEBUG_VERTEX",
                             "NWIIU_GPU_DEBUG_FRAGMENT", "NWIIU_GPU_DEBUG_SAMPLE"}) {
        const char* v = std::getenv(name);
        field(v != nullptr ? v : "", v != nullptr ? std::strlen(v) + 1 : 0);
    }
    // pmrender: raster-state vertex shaders carry the z remap (only salted
    // when on, so existing caches stay valid with the gate off)
    if (const char* r = std::getenv("NWIIU_RASTER_STATE");
        r != nullptr && r[0] != '\0' && r[0] != '0') {
        field("raster-z", 9);
    }
    if (latte_alpha_test_enabled()) {
        field("alpha-test", 11);
    }
    if (latte_alpha_fold_enabled()) {
        field("alpha-fold", 11);
    }
    if (latte_discard_fragdepth_enabled()) {
        field("discard-fragdepth", 18);
        if (latte_discard_fragdepth_mode() == 2) field("fragdepth-less", 15);
        if (const auto ps = latte_discard_fragdepth_ps_list(); !ps.empty())
            field(ps.data(), ps.size());
    }
    if (latte_kcache_rel_enabled()) {
        field("kcache-rel", 11);
    }
    if (latte_export_burst_enabled()) {
        field("export-burst", 13);
    }
    if (latte_sample_c_enabled()) {
        field("sample-c", 9);
    }
    if (latte_spi_map_enabled()) {
        field("spi-map", 8);
    }
    if (latte_mul_nonieee_enabled()) {
        { field("mul-nonieee", 12); const unsigned m = latte_mul_nonieee_ops(); field(&m, sizeof m); }
    }
    if (latte_shader_mask_enabled()) {
        field("shader-mask", 12);
    }
    if (latte_fetch4_enabled()) {
        field("fetch4", 7);
    }
    if (latte_cube_enabled()) {
        field("cube", 5);
        field(&in.ps_cube_mask, sizeof in.ps_cube_mask);
    }
    // wwhd2 NWIIU_TEX_ARRAY: salted only when on (existing caches stay valid
    // with the gate off); the layer mask word then also carries array slots.
    if (latte_tex_array_enabled()) {
        field("tex-array", 10);
        if (!latte_cube_enabled()) {
            field(&in.ps_cube_mask, sizeof in.ps_cube_mask);
        }
    }
    if (latte_pos_invariant_enabled()) {
        field("pos-invariant", 14);
    }
    // wwhd3 NWIIU_EXEC_STACK_FIT: salted only when on (gate off = old keys).
    if (latte_exec_stack_fit_enabled()) {
        field("exec-stack-fit", 15);
    }
    // wwhd4 NWIIU_RT_COMP_MAP: rsw uniform + per-fetch select, salted when on
    if (latte_rt_comp_map_enabled()) {
        field("rt-comp-map-2", 13);  // -2: select chain, no array
    }
    if (latte_trig_turns_enabled()) {
        field("trig-turns", 11);
    }
    // tphd-ingame NWIIU_PS_DEBUG_IN: diagnostic only, salted only when on.
    if (const int gpr = latte_ps_debug_in(); gpr >= 0) {
        field("ps-debug-in", 12);
        field(&gpr, sizeof gpr);
    }
    field(in.vs_regs.data(), in.vs_regs.size_bytes());
    field(in.vs_program.data(), in.vs_program.size_bytes());
    field(in.ps_regs.data(), in.ps_regs.size_bytes());
    field(in.ps_program.data(), in.ps_program.size_bytes());
    field(in.fetch_program.data(), in.fetch_program.size_bytes());
    return ShaderKey{a, b};
}

PrewarmPlan plan_prewarm_record(const ShaderKey& stored, bool have_source,
                                const ShaderKey& recomputed) {
    PrewarmPlan plan;
    plan.key = stored;
    if (have_source && !(recomputed == stored)) {
        plan.key = recomputed;
        plan.rekeyed = true;
    }
    return plan;
}

namespace {
// Same two-lane FNV scheme as content_key (kept separate so the pair key stays
// byte-stable).
class KeyHasher {
public:
    void feed(const void* data, size_t size) {
        a_ = fnv64(data, size, a_);
        const auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) {
            b_ ^= p[i];
            b_ *= 0x9E3779B185EBCA87ull;
            b_ ^= b_ >> 29;
        }
    }
    void field(const void* data, size_t size) {
        const uint64_t n = size;
        feed(&n, sizeof n);
        feed(data, size);
    }
    void u32(uint32_t v) { feed(&v, sizeof v); }
    void header(std::string_view stamp, const char* stage) {
        u32(kFormatVersion);
        field(stamp.data(), stamp.size());
        for (const char* name : {"NWIIU_GPU_DEBUG_SOLID", "NWIIU_GPU_DEBUG_VERTEX",
                                 "NWIIU_GPU_DEBUG_FRAGMENT", "NWIIU_GPU_DEBUG_SAMPLE"}) {
            const char* v = std::getenv(name);
            field(v != nullptr ? v : "", v != nullptr ? std::strlen(v) + 1 : 0);
        }
        if (const char* r = std::getenv("NWIIU_RASTER_STATE");
            r != nullptr && r[0] != '\0' && r[0] != '0') {
            field("raster-z", 9);
        }
        if (latte_pos_invariant_enabled()) {
            field("pos-invariant", 14);
        }
        if (latte_exec_stack_fit_enabled()) {
            field("exec-stack-fit", 15);
        }
        // wwhd4 NWIIU_RT_COMP_MAP: rsw uniform + per-fetch select, salted when on
        if (latte_rt_comp_map_enabled()) {
            field("rt-comp-map-2", 13);  // -2: select chain, no array
        }
        if (latte_alpha_test_enabled()) {
            field("alpha-test", 11);
        }
        if (latte_alpha_fold_enabled()) {
            field("alpha-fold", 11);
        }
        if (latte_discard_fragdepth_enabled()) {
            field("discard-fragdepth", 18);
            if (latte_discard_fragdepth_mode() == 2) field("fragdepth-less", 15);
            if (const auto ps = latte_discard_fragdepth_ps_list(); !ps.empty())
                field(ps.data(), ps.size());
        }
        if (latte_kcache_rel_enabled()) {
            field("kcache-rel", 11);
        }
        if (latte_export_burst_enabled()) {
            field("export-burst", 13);
        }
        if (latte_sample_c_enabled()) {
            field("sample-c", 9);
        }
        if (latte_spi_map_enabled()) {
            field("spi-map", 8);
        }
        if (latte_trig_turns_enabled()) {
            field("trig-turns", 11);
        }
        // tphd-ingame: every gate that changes the emitted stage text must be
        // in the stage key. MUL_NONIEEE and FETCH4 were only in content_key, so
        // toggling them over a warm st/ cache silently reused the old stages
        // (a "MUL_NONIEEE=1" A/B ran the IEEE shaders). Salted only when on.
        if (latte_mul_nonieee_enabled()) {
            field("mul-nonieee", 12);
            const unsigned m = latte_mul_nonieee_ops();
            field(&m, sizeof m);
        }
        if (latte_fetch4_enabled()) {
            field("fetch4", 7);
        }
        if (const int gpr = latte_ps_debug_in(); gpr >= 0) {
            field("ps-debug-in", 12);
            field(&gpr, sizeof gpr);
        }
        field(stage, std::strlen(stage));
    }
    // Stamp-free, env-free header for the shader ids (pmprep).
    void header_id(const char* stage) {
        u32(kFormatVersion);
        field("id", 3);
        if (latte_spi_map_enabled()) {
            field("spi-map", 8);
        }
        if (latte_mul_nonieee_enabled()) {
            { field("mul-nonieee", 12); const unsigned m = latte_mul_nonieee_ops(); field(&m, sizeof m); }
        }
        if (latte_shader_mask_enabled()) {
            field("shader-mask", 12);
        }
        if (latte_cube_enabled()) {
            field("cube", 5);
        }
        if (latte_tex_array_enabled()) {
            field("tex-array", 10);
        }
        if (latte_exec_stack_fit_enabled()) {
            field("exec-stack-fit", 15);
        }
        // wwhd4 NWIIU_RT_COMP_MAP: rsw uniform + per-fetch select, salted when on
        if (latte_rt_comp_map_enabled()) {
            field("rt-comp-map-2", 13);  // -2: select chain, no array
        }
        if (latte_fetch4_enabled()) {
            field("fetch4", 7);
        }
        if (latte_trig_turns_enabled()) {
            field("trig-turns", 11);
        }
        field(stage, std::strlen(stage));
    }
    ShaderKey key() const { return ShaderKey{a_, b_}; }

private:
    uint64_t a_ = 14695981039346656037ull;
    uint64_t b_ = 0x84222325CBF29CE4ull;
};
}  // namespace

std::vector<VertexSigEntry> vertex_signature(std::span<const LatteVertexInput> inputs) {
    std::vector<VertexSigEntry> sig;
    sig.reserve(inputs.size());
    for (const auto& i : inputs) {
        sig.push_back({i.semantic, latte_format_components(i.data_format), i.dst_sel});
    }
    return sig;
}

namespace {
void feed_ps_body(KeyHasher& h, std::span<const uint8_t> ps_program,
                  std::span<const uint32_t> ps_regs, uint32_t cube_mask);
}  // namespace

ShaderKey ps_stage_key(std::span<const uint8_t> ps_program, std::string_view stamp,
                       std::span<const uint32_t> ps_regs, uint32_t cube_mask) {
    KeyHasher h;
    h.header(stamp, "PS");
    feed_ps_body(h, ps_program, ps_regs, cube_mask);
    return h.key();
}

ShaderKey ps_stage_full_id(std::span<const uint8_t> ps_program,
                           std::span<const uint32_t> ps_regs, uint32_t cube_mask) {
    KeyHasher h;
    h.header_id("PSF");
    feed_ps_body(h, ps_program, ps_regs, cube_mask);
    return h.key();
}

bool ps_stage_needs_regs() {
    return latte_cube_enabled() || latte_shader_mask_enabled() || latte_spi_map_enabled();
}

namespace {
void feed_ps_body(KeyHasher& h, std::span<const uint8_t> ps_program,
                  std::span<const uint32_t> ps_regs, uint32_t cube_mask) {
    h.field(ps_program.data(), ps_program.size_bytes());
    if (latte_cube_enabled()) {
        h.u32(0x43554245u);
        h.u32(cube_mask);
    } else if (latte_tex_array_enabled()) {
        h.u32(0x54415252u);  // "TARR": the layer mask without the cube gate
        h.u32(cube_mask);
    }
    if (latte_shader_mask_enabled() && ps_regs.size() > 37) {
        h.u32(0x5348u);
        h.u32(ps_regs[37]);
    }
    if (latte_spi_map_enabled() && ps_regs.size() >= 5) {
        int32_t loc[30];
        uint32_t def[30];
        const uint32_t n = latte_ps_in_locations(ps_regs, loc, def);
        h.u32(n);
        h.u32(ps_regs[2]);  // position / front-face input registers
        h.u32(ps_regs[3]);
        for (uint32_t i = 0; i < n; ++i) {
            h.u32(static_cast<uint32_t>(loc[i]));
            h.u32(def[i]);
        }
    }
}
}  // namespace

namespace {
void feed_vs_body(KeyHasher& h, std::span<const uint8_t> vs_program,
                  std::span<const uint32_t> vs_regs,
                  std::span<const VertexSigEntry> signature) {
    h.field(vs_program.data(), vs_program.size_bytes());
    // the semantic table exactly as the translator reads it
    if (vs_regs.size() > 17) {
        const uint32_t n = static_cast<uint32_t>(
            std::min<size_t>({vs_regs[16], 32, vs_regs.size() - 17}));
        h.u32(n);
        for (uint32_t i = 0; i < n; ++i) {
            h.u32(vs_regs[17 + i] & 0xFFu);
        }
    } else {
        h.u32(0xFFFFFFFFu);  // no table: semantic + 1 mapping
    }
    if (latte_spi_map_enabled()) {
        int32_t loc[30];
        latte_vs_out_locations(vs_regs, loc);
        for (const int32_t l : loc) {
            h.u32(static_cast<uint32_t>(l));
        }
    }
    h.u32(static_cast<uint32_t>(signature.size()));
    for (const auto& e : signature) {
        h.u32(e.semantic);
        h.u32(e.components);
        for (uint32_t d : e.dst_sel) {
            h.u32(d);
        }
    }
}
}  // namespace

ShaderKey vs_stage_key(std::span<const uint8_t> vs_program,
                       std::span<const uint32_t> vs_regs,
                       std::span<const VertexSigEntry> signature,
                       std::string_view stamp) {
    KeyHasher h;
    h.header(stamp, "VS");
    feed_vs_body(h, vs_program, vs_regs, signature);
    return h.key();
}

ShaderKey staged_pair_key(const ShaderKey& record_key, const ShaderKey& vs_stage,
                          const ShaderKey& ps_stage, std::string_view stamp) {
    KeyHasher h;
    h.header(stamp, "SPAIR");
    for (const ShaderKey& k : {record_key, vs_stage, ps_stage}) {
        h.u32(static_cast<uint32_t>(k.lo));
        h.u32(static_cast<uint32_t>(k.lo >> 32));
        h.u32(static_cast<uint32_t>(k.hi));
        h.u32(static_cast<uint32_t>(k.hi >> 32));
    }
    return h.key();
}

ShaderKey vs_stage_id(std::span<const uint8_t> vs_program,
                      std::span<const uint32_t> vs_regs,
                      std::span<const VertexSigEntry> signature) {
    KeyHasher h;
    h.header_id("VS");
    feed_vs_body(h, vs_program, vs_regs, signature);
    return h.key();
}

ShaderKey ps_stage_id(std::span<const uint8_t> ps_program) {
    KeyHasher h;
    h.header_id("PS");
    h.field(ps_program.data(), ps_program.size_bytes());
    return h.key();
}

ShaderKey program_id(std::span<const uint8_t> program) {
    return {fnv64(program.data(), program.size()),
            fnv64(program.data(), program.size(), 0x84222325CBF29CE4ull)};
}

std::vector<uint8_t> serialize_record_ext(const PipelineRecord& r) {
    Writer w;
    w.out = record_bytes(r);
    w.put<uint64_t>(r.format_pack);
    w.put<uint64_t>(r.raster_key);
    w.put<uint64_t>(r.vs_id.lo);
    w.put<uint64_t>(r.vs_id.hi);
    w.put<uint64_t>(r.ps_id.lo);
    w.put<uint64_t>(r.ps_id.hi);
    w.put<uint32_t>(r.mrt_masks);
    for (const uint32_t word : r.mrt_blend) {
        w.put<uint32_t>(word);
    }
    if (r.ps_full.lo != 0 || r.ps_full.hi != 0) {  // csshaderlist tail (only when known)
        w.put<uint32_t>(kPsFullTag);
        w.put<uint64_t>(r.ps_full.lo);
        w.put<uint64_t>(r.ps_full.hi);
        w.put<uint32_t>(r.ps_cube);
    }
    return std::move(w.out);
}

bool parse_record_ext(std::span<const uint8_t> bytes, PipelineRecord& r) {
    // Newest layout first (ids + mrt tail), then the pre-wwhd7 one (ids only).
    constexpr size_t kIdTail = 6 * 8;
    constexpr size_t kMrtTail = 8 * 4;
    constexpr size_t kPsTail = 4 + 16 + 4;
    for (const size_t tail : {kIdTail + kMrtTail + kPsTail, kIdTail + kMrtTail, kIdTail}) {
        if (bytes.size() < tail) {
            continue;
        }
        PipelineRecord candidate;
        if (!parse_record(bytes.first(bytes.size() - tail), candidate)) {
            continue;
        }
        Reader rd(bytes.last(tail));
        candidate.format_pack = rd.get<uint64_t>();
        candidate.raster_key = rd.get<uint64_t>();
        candidate.vs_id.lo = rd.get<uint64_t>();
        candidate.vs_id.hi = rd.get<uint64_t>();
        candidate.ps_id.lo = rd.get<uint64_t>();
        candidate.ps_id.hi = rd.get<uint64_t>();
        if (tail >= kIdTail + kMrtTail) {
            candidate.mrt_masks = rd.get<uint32_t>();
            for (auto& word : candidate.mrt_blend) {
                word = rd.get<uint32_t>();
            }
        }
        if (tail == kIdTail + kMrtTail + kPsTail) {
            if (rd.get<uint32_t>() != kPsFullTag) {
                continue;
            }
            candidate.ps_full.lo = rd.get<uint64_t>();
            candidate.ps_full.hi = rd.get<uint64_t>();
            candidate.ps_cube = rd.get<uint32_t>();
        }
        if (rd.at_end()) {
            r = std::move(candidate);
            return true;
        }
    }
    return false;
}

std::vector<uint8_t> serialize_stage(const LatteStage& st) {
    Writer w;
    w.vec(st.spirv);
    w.vec(st.sampler_slots);
    w.put<uint32_t>(static_cast<uint32_t>(st.uniform_blocks.size()));
    for (const auto& b : st.uniform_blocks) {
        w.put<uint32_t>(b.block);
        w.put<uint32_t>(b.vector);
    }
    w.vec(st.fetch_blocks);
    return std::move(w.out);
}

bool deserialize_stage(std::span<const uint8_t> bytes, LatteStage& st) {
    Reader r(bytes);
    LatteStage out;
    r.vec(out.spirv);
    r.vec(out.sampler_slots);
    const uint32_t count = r.get<uint32_t>();
    if (!r.ok() || count > 4096) {
        return false;
    }
    out.uniform_blocks.resize(count);
    for (auto& b : out.uniform_blocks) {
        b.block = r.get<uint32_t>();
        b.vector = r.get<uint32_t>();
    }
    r.vec(out.fetch_blocks);
    if (!r.at_end() || out.spirv.empty() || out.spirv[0] != 0x07230203u) {
        return false;
    }
    st = std::move(out);
    return true;
}

std::vector<uint8_t> serialize_translation(const LatteTranslation& t) {
    Writer w;
    w.vec(t.vertex_spirv);
    w.vec(t.fragment_spirv);
    w.put<uint32_t>(static_cast<uint32_t>(t.vertex_inputs.size()));
    for (const auto& i : t.vertex_inputs) {
        w.put<uint32_t>(i.semantic);
        w.put<uint32_t>(i.buffer);
        w.put<uint32_t>(i.offset);
        w.put<uint32_t>(i.data_format);
        w.put<uint32_t>(i.num_format);
        w.put<uint8_t>(i.is_signed ? 1 : 0);
        for (uint32_t d : i.dst_sel) {
            w.put<uint32_t>(d);
        }
        w.put<uint32_t>(i.endian);
    }
    w.vec(t.vs_sampler_slots);
    w.vec(t.ps_sampler_slots);
    for (const auto* blocks : {&t.vertex_uniform_blocks, &t.fragment_uniform_blocks}) {
        w.put<uint32_t>(static_cast<uint32_t>(blocks->size()));
        for (const auto& b : *blocks) {
            w.put<uint32_t>(b.block);
            w.put<uint32_t>(b.vector);
        }
    }
    w.vec(t.vertex_fetch_blocks);
    w.vec(t.fragment_fetch_blocks);
    // GLSL is diagnostics only and not cached; runs that print or dump it
    // (NWIIU_SHADER_DUMP, RECT_DUMP, ...) must run with the cache off.
    return std::move(w.out);
}

bool deserialize_translation(std::span<const uint8_t> bytes, LatteTranslation& t) {
    Reader r(bytes);
    LatteTranslation out;
    r.vec(out.vertex_spirv);
    r.vec(out.fragment_spirv);
    const uint32_t n = r.get<uint32_t>();
    if (!r.ok() || n > 4096) {
        return false;
    }
    out.vertex_inputs.resize(n);
    for (auto& i : out.vertex_inputs) {
        i.semantic = r.get<uint32_t>();
        i.buffer = r.get<uint32_t>();
        i.offset = r.get<uint32_t>();
        i.data_format = r.get<uint32_t>();
        i.num_format = r.get<uint32_t>();
        i.is_signed = r.get<uint8_t>() != 0;
        for (auto& d : i.dst_sel) {
            d = r.get<uint32_t>();
        }
        i.endian = r.get<uint32_t>();
    }
    r.vec(out.vs_sampler_slots);
    r.vec(out.ps_sampler_slots);
    for (auto* blocks : {&out.vertex_uniform_blocks, &out.fragment_uniform_blocks}) {
        const uint32_t count = r.get<uint32_t>();
        if (!r.ok() || count > 4096) {
            return false;
        }
        blocks->resize(count);
        for (auto& b : *blocks) {
            b.block = r.get<uint32_t>();
            b.vector = r.get<uint32_t>();
        }
    }
    r.vec(out.vertex_fetch_blocks);
    r.vec(out.fragment_fetch_blocks);
    if (!r.at_end() || out.vertex_spirv.empty() || out.fragment_spirv.empty() ||
        out.vertex_spirv[0] != 0x07230203u || out.fragment_spirv[0] != 0x07230203u) {
        return false;  // truncated, trailing garbage, or not SPIR-V
    }
    t = std::move(out);
    return true;
}

std::vector<uint8_t> serialize_source(const ShaderSource& s) {
    Writer w;
    w.vec(s.vs_regs);
    w.vec(s.ps_regs);
    w.vec(s.vs_program);
    w.vec(s.ps_program);
    w.vec(s.fetch_program);
    return std::move(w.out);
}

bool deserialize_source(std::span<const uint8_t> bytes, ShaderSource& s) {
    Reader r(bytes);
    ShaderSource out;
    r.vec(out.vs_regs);
    r.vec(out.ps_regs);
    r.vec(out.vs_program);
    r.vec(out.ps_program);
    r.vec(out.fetch_program);
    if (!r.at_end()) {
        return false;
    }
    s = std::move(out);
    return true;
}

// ---------------------------------------------------------------- disk cache

uint64_t page_in_dir(const std::filesystem::path& dir, const std::vector<std::string>& subs,
                     uint64_t max_bytes, uint64_t* files) {
    uint64_t total = 0, n = 0;
    std::vector<char> buf(1 << 20);
    for (const auto& sub : subs) {
        std::error_code ec;
        std::vector<std::filesystem::path> paths;
        for (std::filesystem::directory_iterator it(dir / sub, ec), end; !ec && it != end;
             it.increment(ec)) {
            if (it->is_regular_file(ec)) paths.push_back(it->path());
        }
        std::sort(paths.begin(), paths.end());
        for (const auto& path : paths) {
            if (total >= max_bytes) break;
            FILE* f = std::fopen(path.string().c_str(), "rb");
            if (f == nullptr) continue;
            size_t got = 0;
            while (total < max_bytes && (got = std::fread(buf.data(), 1, buf.size(), f)) > 0) {
                total += got;
            }
            std::fclose(f);
            ++n;
        }
    }
    if (files != nullptr) *files = n;
    return total;
}

// ------------------------------------------------- scoped page-in (hitches)

bool PageInJournal::valid(const std::string& rel) {
    // "tr/" + 32 hex + ".nwtr" or "st/" + 32 hex + ".nwst"
    if (rel.size() != 3 + 32 + 5) return false;
    const bool tr = rel.compare(0, 3, "tr/") == 0 && rel.compare(35, 5, ".nwtr") == 0;
    const bool st = rel.compare(0, 3, "st/") == 0 && rel.compare(35, 5, ".nwst") == 0;
    if (!tr && !st) return false;
    for (size_t i = 3; i < 35; ++i) {
        const char c = rel[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

PageInJournal::PageInJournal(std::filesystem::path file, size_t cap)
    : file_(std::move(file)), cap_(cap) {
    std::ifstream in(file_, std::ios::binary);
    if (!in) return;
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(pos, end - pos);
        if (valid(line) && entries_.size() < cap_ && seen_.insert(line).second) {
            entries_.push_back(line);
        }
        pos = end + 1;
    }
    order_ = entries_;
    cut_line_ = !text.empty() && text.back() != '\n';
}

bool PageInJournal::record(const std::string& rel) {
    if (!valid(rel)) return false;
    std::lock_guard lock(mutex_);
    if (seen_.count(rel) != 0) return false;
    if (seen_.size() >= cap_) {
        if (!full_logged_) {
            full_logged_ = true;
            std::fprintf(stderr,
                         "SHADER-CACHE-PAGEIN-FULL journal=%s entries=%zu: new loads are not "
                         "recorded until missing entries are pruned\n",
                         file_.string().c_str(), seen_.size());
        }
        return false;
    }
    seen_.insert(rel);
    order_.push_back(rel);
    if (FILE* f = std::fopen(file_.string().c_str(), "a")) {
        if (cut_line_) std::fputc('\n', f);
        std::fprintf(f, "%s\n", rel.c_str());
        std::fclose(f);
        cut_line_ = false;
    }
    return true;
}

size_t PageInJournal::prune(const std::vector<std::string>& gone) {
    std::lock_guard lock(mutex_);
    size_t dropped = 0;
    for (const auto& g : gone) dropped += seen_.erase(g);
    if (dropped == 0) return 0;
    order_.erase(std::remove_if(order_.begin(), order_.end(),
                                [&](const std::string& e) { return seen_.count(e) == 0; }),
                 order_.end());
    // rewrite: temp file + rename, so a crash leaves the old or the new list
    const auto tmp = file_.string() + ".tmp";
    if (FILE* f = std::fopen(tmp.c_str(), "w")) {
        for (const auto& e : order_) std::fprintf(f, "%s\n", e.c_str());
        const bool ok = std::fflush(f) == 0;
        std::fclose(f);
        std::error_code ec;
        if (ok) std::filesystem::rename(tmp, file_, ec);
        if (!ok || ec) std::filesystem::remove(tmp, ec);
    }
    cut_line_ = false;
    full_logged_ = false;
    return dropped;
}

size_t PageInJournal::size() const {
    std::lock_guard lock(mutex_);
    return seen_.size();
}

bool PageInJournal::full_logged() const {
    std::lock_guard lock(mutex_);
    return full_logged_;
}

uint64_t page_in_list(const std::filesystem::path& dir, const std::vector<std::string>& rel,
                      uint64_t max_bytes, uint64_t* files, std::vector<std::string>* missing) {
    uint64_t total = 0, n = 0;
    std::vector<char> buf(1 << 20);
    for (const auto& r : rel) {
        if (total >= max_bytes) break;
        if (!PageInJournal::valid(r)) continue;
        FILE* f = std::fopen((dir / r).string().c_str(), "rb");
        if (f == nullptr) {
            if (missing != nullptr && errno == ENOENT) missing->push_back(r);
            continue;
        }
        size_t got = 0;
        while (total < max_bytes && (got = std::fread(buf.data(), 1, buf.size(), f)) > 0) {
            total += got;
        }
        std::fclose(f);
        ++n;
    }
    if (files != nullptr) *files = n;
    return total;
}

int parse_page_in_mode(const char* v) {
    if (v == nullptr || v[0] == '\0') return 0;
    if (std::strcmp(v, "1") == 0) return 1;
    if (std::strcmp(v, "all") == 0) return 2;
    return 0;
}

void ShaderDiskCache::record_hit(const char* sub, const ShaderKey& key, const char* ext) {
    if (page_in_ && !progress::t_replay_thread) {
        page_in_->record(std::string(sub) + "/" + key.hex() + ext);
    }
}

ShaderDiskCache::ShaderDiskCache(std::filesystem::path dir)
    : dir_(std::move(dir)) {}

std::filesystem::path ShaderDiskCache::path(const char* sub, const ShaderKey& key,
                                            const char* ext) const {
    return dir_ / sub / (key.hex() + ext);
}

ShaderDiskCache::Load ShaderDiskCache::load(const ShaderKey& key,
                                            LatteTranslation& out) {
    const auto file = path("tr", key, ".nwtr");
    std::vector<uint8_t> bytes;
    Load result = Load::miss;
    if (std::filesystem::exists(file)) {
        std::span<const uint8_t> payload;
        if (read_file(file, bytes) && unwrap(kTrMagic, key, bytes, payload) &&
            deserialize_translation(payload, out)) {
            out.cache_key = {key.lo, key.hi};
            result = Load::hit;
            record_hit("tr", key, ".nwtr");
        } else {
            result = Load::corrupt;
            std::error_code ec;
            std::filesystem::remove(file, ec);  // recovered by the next store
        }
    }
    std::lock_guard lock(mutex_);
    (result == Load::hit ? stats_.hits
                         : result == Load::corrupt ? stats_.corrupt
                                                   : stats_.misses)++;
    return result;
}

bool ShaderDiskCache::store(const ShaderKey& key, const LatteTranslation& t) {
    const bool ok = write_file_atomic(
        path("tr", key, ".nwtr"),
        wrap(kTrMagic, key, serialize_translation(t)));
    if (ok) {
        std::lock_guard lock(mutex_);
        ++stats_.stores;
    }
    return ok;
}

ShaderDiskCache::Load ShaderDiskCache::load_stage(const ShaderKey& key,
                                                  LatteStage& out) {
    const auto file = path("st", key, ".nwst");
    std::vector<uint8_t> bytes;
    Load result = Load::miss;
    if (std::filesystem::exists(file)) {
        std::span<const uint8_t> payload;
        if (read_file(file, bytes) && unwrap(kStMagic, key, bytes, payload) &&
            deserialize_stage(payload, out)) {
            result = Load::hit;
            record_hit("st", key, ".nwst");
        } else {
            result = Load::corrupt;
            std::error_code ec;
            std::filesystem::remove(file, ec);
        }
    }
    std::lock_guard lock(mutex_);
    (result == Load::hit ? stage_stats_.hits
                         : result == Load::corrupt ? stage_stats_.corrupt
                                                   : stage_stats_.misses)++;
    return result;
}

bool ShaderDiskCache::store_stage(const ShaderKey& key, const LatteStage& s) {
    const bool ok = write_file_atomic(path("st", key, ".nwst"),
                                      wrap(kStMagic, key, serialize_stage(s)));
    if (ok) {
        std::lock_guard lock(mutex_);
        ++stage_stats_.stores;
    }
    return ok;
}

bool ShaderDiskCache::has_stage(const ShaderKey& key) const {
    return std::filesystem::exists(path("st", key, ".nwst"));
}

CacheStats ShaderDiskCache::stage_stats() const {
    std::lock_guard lock(mutex_);
    return stage_stats_;
}

bool ShaderDiskCache::has_source(const ShaderKey& key) const {
    return std::filesystem::exists(path("src", key, ".nwsrc"));
}

bool ShaderDiskCache::store_source(const ShaderKey& key, const ShaderSource& s) {
    if (s.has_cube) {
        std::vector<uint8_t> cube(4);
        std::memcpy(cube.data(), &s.ps_cube_mask, 4);
        write_file_atomic(path("src", key, ".nwcm"), wrap(kCubeMagic, key, cube));
    }
    return write_file_atomic(path("src", key, ".nwsrc"),
                             wrap(kSrcMagic, key, serialize_source(s)));
}

bool ShaderDiskCache::has_source_cube(const ShaderKey& key) const {
    return std::filesystem::exists(path("src", key, ".nwcm"));
}

bool ShaderDiskCache::load_source(const ShaderKey& key, ShaderSource& out) {
    const auto file = path("src", key, ".nwsrc");
    std::vector<uint8_t> bytes;
    std::span<const uint8_t> payload;
    if (!read_file(file, bytes)) {
        return false;
    }
    if (unwrap(kSrcMagic, key, bytes, payload) &&
        deserialize_source(payload, out)) {
        std::vector<uint8_t> cube_bytes;
        std::span<const uint8_t> cube;
        out.has_cube = false;
        out.ps_cube_mask = 0;
        if (read_file(path("src", key, ".nwcm"), cube_bytes) &&
            unwrap(kCubeMagic, key, cube_bytes, cube) && cube.size() == 4) {
            std::memcpy(&out.ps_cube_mask, cube.data(), 4);
            out.has_cube = true;
        }
        return true;
    }
    std::error_code ec;
    std::filesystem::remove(file, ec);
    return false;
}

CacheStats ShaderDiskCache::stats() const {
    std::lock_guard lock(mutex_);
    return stats_;
}

// ------------------------------------------------------------------- journal

PipelineJournal::PipelineJournal(std::filesystem::path file, bool ext)
    : file_(std::move(file)), ext_(ext) {}

std::vector<PipelineRecord> PipelineJournal::read(uint64_t* dropped, uint64_t* tail) const {
    std::vector<PipelineRecord> out;
    std::vector<uint8_t> bytes;
    if (dropped != nullptr) {
        *dropped = 0;
    }
    if (tail != nullptr) {
        *tail = 0;
    }
    if (!read_file(file_, bytes)) {
        return out;
    }
    const uint32_t want_magic = ext_ ? kJr2Magic : kJrMagic;
    // One whole, checksummed record at `pos`: its size, or 0.
    const auto record_at = [&](size_t pos, PipelineRecord& r) -> size_t {
        if (bytes.size() - pos < 8) {
            return 0;
        }
        uint32_t magic, len;
        std::memcpy(&magic, &bytes[pos], 4);
        std::memcpy(&len, &bytes[pos + 4], 4);
        if (magic != want_magic || len > (1u << 20) ||
            bytes.size() - pos - 8 < static_cast<uint64_t>(len) + 8) {
            return 0;
        }
        const auto payload = std::span<const uint8_t>(bytes).subspan(pos + 8, len);
        uint64_t sum;
        std::memcpy(&sum, &bytes[pos + 8 + len], 8);
        if (fnv64(payload.data(), payload.size()) != sum ||
            !(ext_ ? parse_record_ext(payload, r) : parse_record(payload, r))) {
            return 0;
        }
        return 8 + size_t{len} + 8;
    };
    size_t pos = 0;
    while (pos < bytes.size()) {
        PipelineRecord r;
        if (const size_t n = record_at(pos, r); n != 0) {
            out.push_back(std::move(r));
            pos += n;
            continue;
        }
        // A damaged record (a writer that died mid-record while another process kept appending, a
        // short write): skip to the next whole record instead of losing everything after it.
        size_t next = pos + 1;
        PipelineRecord probe;
        while (next < bytes.size() && record_at(next, probe) == 0) {
            ++next;
        }
        if (dropped != nullptr) {
            *dropped += next - pos;
        }
        if (next >= bytes.size()) {
            if (tail != nullptr) {
                *tail = bytes.size() - pos;
            }
            break;
        }
        pos = next;
    }
    return out;
}

void PipelineJournal::load_known() {
    if (loaded_) {
        return;
    }
    loaded_ = true;
    uint64_t tail = 0;
    for (const auto& r : read(nullptr, &tail)) {
        known_.insert(ext_ ? serialize_record_ext(r) : record_bytes(r));
    }
    if (tail != 0) {
        // Damaged tail (crash mid-write): cut it so new records stay readable. Only the tail:
        // damage with whole records after it is skipped by read() and left in place.
        std::error_code ec;
        const auto size = std::filesystem::file_size(file_, ec);
        if (!ec && size >= tail) {
            std::filesystem::resize_file(file_, size - tail, ec);
        }
    }
}

bool PipelineJournal::append(const PipelineRecord& record) {
    const auto payload = ext_ ? serialize_record_ext(record) : record_bytes(record);
    std::lock_guard lock(mutex_);
    load_known();
    if (!known_.insert(payload).second) {
        return false;
    }
    Writer w;
    w.put<uint32_t>(ext_ ? kJr2Magic : kJrMagic);
    w.put<uint32_t>(static_cast<uint32_t>(payload.size()));
    w.out.insert(w.out.end(), payload.begin(), payload.end());
    w.put<uint64_t>(fnv64(payload.data(), payload.size()));
    std::error_code ec;
    std::filesystem::create_directories(file_.parent_path(), ec);
    const int fd = ::open(file_.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd < 0) {
        return false;
    }
    // One write() per record: O_APPEND keeps concurrent processes' records whole.
    const bool ok = ::write(fd, w.out.data(), w.out.size()) ==
                    static_cast<ssize_t>(w.out.size());
    ::close(fd);
    return ok;
}

size_t PipelineJournal::rewrite(const std::vector<PipelineRecord>& updates) {
    if (!ext_) {
        return 0;  // the legacy file keeps its layout for older builds
    }
    std::lock_guard lock(mutex_);
    auto records = read();
    const auto identity = [](PipelineRecord r) {
        r.key = {};
        r.vs_id = {};
        r.ps_id = {};
        r.ps_full = {};
        r.ps_cube = 0;
        return serialize_record_ext(r);
    };
    std::map<std::vector<uint8_t>, size_t> at;
    std::vector<PipelineRecord> out;
    for (auto& r : records) {
        if (at.emplace(identity(r), out.size()).second) out.push_back(std::move(r));
    }
    for (const auto& u : updates) {
        const auto [it, inserted] = at.emplace(identity(u), out.size());
        if (inserted) out.push_back(u);
        else out[it->second] = u;
    }
    std::vector<uint8_t> bytes;
    for (const auto& r : out) {
        const auto payload = serialize_record_ext(r);
        Writer w;
        w.put<uint32_t>(kJr2Magic);
        w.put<uint32_t>(static_cast<uint32_t>(payload.size()));
        w.out.insert(w.out.end(), payload.begin(), payload.end());
        w.put<uint64_t>(fnv64(payload.data(), payload.size()));
        bytes.insert(bytes.end(), w.out.begin(), w.out.end());
    }
    if (!write_file_atomic(file_, bytes)) {
        return 0;
    }
    known_.clear();
    loaded_ = false;
    return out.size();
}

bool journal_rewrite_enabled() {  // read per prewarm (once per launch)
    if (const char* v = std::getenv("NWIIU_JOURNAL_REWRITE"); v != nullptr && v[0] != '\0') {
        return v[0] == '1';
    }
    const char* l = std::getenv("NWIIU_SHADER_LIST");
    return l != nullptr && l[0] == '1';
}

size_t PipelineJournal::known() const {
    std::lock_guard lock(mutex_);
    const_cast<PipelineJournal*>(this)->load_known();
    return known_.size();
}

// ---------------------------------------------------------------- the facade

PrewarmJob::PrewarmJob(std::function<PrewarmResult()> fn)
    : thread_([this, fn = std::move(fn)] {
          result_ = fn();
          done_.store(true, std::memory_order_release);
      }) {}

PrewarmJob::PrewarmJob(std::function<PrewarmResult(const std::atomic<bool>*)> fn)
    : thread_([this, fn = std::move(fn)] {
          result_ = fn(&cancel_);
          done_.store(true, std::memory_order_release);
      }) {}

PrewarmJob::~PrewarmJob() { wait(); }

PrewarmResult PrewarmJob::wait() {
    if (thread_.joinable()) {
        thread_.join();
    }
    return result_;
}

unsigned prewarm_thread_count(const char* env, unsigned cores) {
    if (env != nullptr && std::strcmp(env, "auto") == 0) {
        return std::clamp<unsigned>(cores, 1, 16);
    }
    if (env != nullptr) {
        const long n = std::strtol(env, nullptr, 10);
        if (n > 0) {
            return static_cast<unsigned>(std::min<long>(n, 32));
        }
    }
    return std::clamp<unsigned>(cores > 2 ? cores - 2 : 1, 1, 4);
}

size_t partition_priority(std::vector<PipelineRecord>& records, const std::vector<uint64_t>& ids,
                          const std::function<uint64_t(const PipelineRecord&)>& identity) {
    const auto mid = std::stable_partition(records.begin(), records.end(), [&](const PipelineRecord& r) {
        return std::binary_search(ids.begin(), ids.end(), identity(r));
    });
    return static_cast<size_t>(mid - records.begin());
}

void ShaderCache::set_prewarm_priority(std::vector<uint64_t> identities) {
    std::sort(identities.begin(), identities.end());
    identities.erase(std::unique(identities.begin(), identities.end()), identities.end());
    prio_ids_ = std::move(identities);
    prio_total_.store(0, std::memory_order_relaxed);
    prio_finished_.store(false, std::memory_order_release);  // a stale flag must not close the next card
}

std::unique_ptr<PrewarmJob> ShaderCache::prewarm_async(BuildFn build,
                                                       unsigned threads,
                                                       uint64_t deadline_ms) {
    return std::make_unique<PrewarmJob>(
        [this, build = std::move(build), threads, deadline_ms](const std::atomic<bool>* cancel) {
            return prewarm(build, threads, deadline_ms, cancel);
        });
}

std::string build_stamp() { return NWIIU_TRANSLATOR_STAMP; }

ShaderCache::ShaderCache(std::filesystem::path dir, std::string stamp,
                         Translator translator, bool read_only)
    : disk_(dir),
      journal_(dir / "pipelines.nwj"),
      journal_ext_(dir / "pipelines2.nwj", true),
      stamp_(std::move(stamp)),
      translator_(translator != nullptr ? translator : &translate_latte),
      read_only_(read_only),
      use_stages_(translator == nullptr) {}

std::filesystem::path ShaderCache::default_dir() {
    if (const char* d = std::getenv("NWIIU_SHADER_CACHE_DIR"); d && d[0]) {
        return d;
    }
    const char* home = std::getenv("HOME");
    const char* profile = std::getenv("NWIIU_SHADER_PROFILE");
    return std::filesystem::path(home != nullptr ? home : ".") / ".cache" /
           "nwiiu" / "shaders" / (profile && profile[0] ? profile : "default");
}

ShaderCache* ShaderCache::instance() {
    static ShaderCache* cache = []() -> ShaderCache* {
        const char* on = std::getenv("NWIIU_SHADER_CACHE");
        const char* dir = std::getenv("NWIIU_SHADER_CACHE_DIR");
        const char* prewarm = std::getenv("NWIIU_SHADER_PREWARM");
        const bool off = on != nullptr && on[0] == '0';
        const bool enabled = !off && ((on != nullptr && on[0] == '1') ||
                                      (dir != nullptr && dir[0] != 0));
        if (enabled) {
            auto* c = new ShaderCache(default_dir(), build_stamp());
            if (const int mode = parse_page_in_mode(std::getenv("NWIIU_SHADER_CACHE_PAGEIN"));
                mode != 0) {
                const char* mb = std::getenv("NWIIU_SHADER_CACHE_PAGEIN_MB");
                const unsigned long m = mb != nullptr ? std::strtoul(mb, nullptr, 10) : 0;
                const uint64_t cap = uint64_t{m >= 1 && m <= 8192 ? m : 512} << 20;
                std::vector<std::string> listed;
                std::shared_ptr<PageInJournal> journal;
                if (mode == 1) {  // hitches: scoped to what play loaded before
                    journal = std::make_shared<PageInJournal>(default_dir() / "pagein.nwpi");
                    listed = journal->entries();
                    c->disk().set_page_in_journal(journal);
                }
                std::thread([dir = default_dir(), cap, mode, listed = std::move(listed), journal] {
                    const auto t0 = std::chrono::steady_clock::now();
                    uint64_t files = 0;
                    std::vector<std::string> missing;
                    const uint64_t bytes = mode == 1 ? page_in_list(dir, listed, cap, &files, &missing)
                                                     : page_in_dir(dir, {"tr", "st", "msl"}, cap, &files);
                    const size_t pruned = journal ? journal->prune(missing) : 0;  // files gone
                    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now() - t0).count();
                    std::fprintf(stderr,
                                 "SHADER-CACHE-PAGEIN mode=%s listed=%zu files=%llu mb=%.1f ms=%lld "
                                 "pruned=%zu\n",
                                 mode == 1 ? "journal" : "all", listed.size(),
                                 static_cast<unsigned long long>(files),
                                 static_cast<double>(bytes) / (1 << 20), static_cast<long long>(ms),
                                 pruned);
                }).detach();
            }
            return c;
        }
        // Cache off: the prewarm-from-journal path stays on by default and
        // replays an existing journal read-only.
        const bool prewarm_off = prewarm != nullptr && prewarm[0] == '0';
        const char* list = std::getenv("NWIIU_PREWARM_LIST");
        const bool has_list = list != nullptr && list[0] != '\0' && list[0] != '0' &&
                              std::filesystem::exists(list);
        if (!off && !prewarm_off && has_list) {
            return new ShaderCache(default_dir(), build_stamp(), nullptr, true);
        }
        if (!off && !prewarm_off &&
            (std::filesystem::exists(default_dir() / "pipelines.nwj") ||
             std::filesystem::exists(default_dir() / "pipelines2.nwj"))) {
            return new ShaderCache(default_dir(), build_stamp(), nullptr, true);
        }
        return nullptr;
    }();
    return cache;
}

void ShaderCache::set_tail_hold_pump(std::function<bool()> pump) {
    std::lock_guard lock(tail_mutex_);
    tail_pump_ = std::move(pump);
    tail_abort_.store(false, std::memory_order_release);  // a new pump owner: a past quit no longer applies
    tail_pump_thread_ = tail_pump_ ? std::this_thread::get_id() : std::thread::id{};
}

bool ShaderCache::service_tail_hold() {
    if (!tail_hold_active()) return false;
    std::function<bool()> pump;
    {
        std::lock_guard lock(tail_mutex_);
        if (tail_pump_ && tail_pump_thread_ == std::this_thread::get_id()) pump = tail_pump_;
    }
    if (!pump) return false;
    if (!pump()) tail_abort_.store(true, std::memory_order_release);
    return true;
}

bool ShaderCache::hold_for_prewarm_tail(uint64_t max_wait_ms) {
    if (progress::t_replay_thread || !tail_pending_.load(std::memory_order_acquire)) {
        return false;
    }
    if (tail_abort_.load(std::memory_order_acquire)) return false;  // window quit: never block again
    const uint64_t t0 = progress::now_ms();
    tail_holds_.fetch_add(1, std::memory_order_relaxed);
    tail_holders_.fetch_add(1, std::memory_order_acq_rel);
    auto& c = progress::counters();
    c.tail_hold.store(true, std::memory_order_relaxed);
    std::function<bool()> pump;
    {
        std::lock_guard lock(tail_mutex_);
        if (tail_pump_ && tail_pump_thread_ == std::this_thread::get_id()) pump = tail_pump_;
    }
    std::fprintf(stderr, "SHADER-PREWARM-TAIL-HOLD begin hold=%llu pump=%d\n",
                 static_cast<unsigned long long>(tail_holds_.load(std::memory_order_relaxed)), pump ? 1 : 0);
    while (tail_pending_.load(std::memory_order_acquire) && progress::now_ms() - t0 < max_wait_ms &&
           !tail_abort_.load(std::memory_order_acquire)) {
        if (pump) {
            if (!pump()) {
                tail_abort_.store(true, std::memory_order_release);
                break;
            }
        } else {
            std::unique_lock lock(tail_mutex_);
            tail_cv_.wait_for(lock, std::chrono::milliseconds(5),
                              [&] { return !tail_pending_.load(std::memory_order_acquire); });
        }
    }
    if (tail_holders_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        c.tail_hold.store(false, std::memory_order_relaxed);
    }
    std::fprintf(stderr, "SHADER-PREWARM-TAIL-HOLD end waited_ms=%llu pending=%d\n",
                 static_cast<unsigned long long>(progress::now_ms() - t0),
                 tail_pending_.load(std::memory_order_acquire) ? 1 : 0);
    return true;
}

LatteTranslation ShaderCache::build(const LatteShaderInput& input,
                                    const ShaderKey& key, int* stage_hits) {
    if (!use_stages_) {
        if (stage_hits != nullptr) {
            *stage_hits = -1;
        }
        return translator_(input);
    }
    auto inputs = stages_.inputs(input.fetch_program, input.vs_regs);
    const auto sig = vertex_signature(inputs);
    const ShaderKey vkey = vs_stage_key(input.vs_program, input.vs_regs, sig, stamp_);
    const ShaderKey pkey = ps_stage_key(input.ps_program, stamp_, input.ps_regs, input.ps_cube_mask);
    LatteStage vs, ps;
    bool vhit = disk_.load_stage(vkey, vs) == ShaderDiskCache::Load::hit;
    bool phit = disk_.load_stage(pkey, ps) == ShaderDiskCache::Load::hit;
    if (!vhit || !phit) {
        if (hold_for_prewarm_tail()) {  // the tail may have built these stages meanwhile
            vhit = disk_.load_stage(vkey, vs) == ShaderDiskCache::Load::hit;
            phit = disk_.load_stage(pkey, ps) == ShaderDiskCache::Load::hit;
        }
    }
    if (stage_hits != nullptr) {
        *stage_hits = (vhit ? 1 : 0) + (phit ? 1 : 0);
    }
    if (!vhit || !phit) {
        progress::LiveScope live(progress::LiveKind::translate);  // counted only when a stage is translated
        if (!vhit) {
            vs = stages_.vertex(input.vs_program, input.vs_regs, inputs);
            if (!read_only_) {
                disk_.store_stage(vkey, vs);
            }
        }
        if (!phit) {
            ps = stages_.pixel(input.ps_program, input.ps_regs, input.ps_cube_mask);
            if (!read_only_) {
                disk_.store_stage(pkey, ps);
            }
        }
        if (progress::log_live(live.elapsed_ms()) && !progress::t_replay_thread) {
            std::fprintf(stderr,
                         "SHADER-LIVE translate %s stage_hits=%d ms=%llu\n",
                         key.hex().c_str(), (vhit ? 1 : 0) + (phit ? 1 : 0),
                         static_cast<unsigned long long>(live.elapsed_ms()));
        }
    }
    return assemble_latte(std::move(vs), std::move(ps), std::move(inputs));
}

bool ShaderCache::load_hit(const LatteShaderInput& input, LatteTranslation& out) {
    const ShaderKey key = content_key(input, stamp_);
    LatteTranslation t;
    if (disk_.load(key, t) != ShaderDiskCache::Load::hit) {
        return false;
    }
    out = std::move(t);
    return true;
}

LatteTranslation ShaderCache::translate(const LatteShaderInput& input) {
    const ShaderKey key = content_key(input, stamp_);
    LatteTranslation t;
    const auto loaded = disk_.load(key, t);
    if (loaded == ShaderDiskCache::Load::hit) {
        if (!read_only_ && (!disk_.has_source(key) || !disk_.has_source_cube(key))) {
            disk_.store_source(key, ShaderSource::from(input));  // incl. a legacy blob's cube sidecar
        }
        return t;
    }
    if (use_stages_) {
        t = build(input, key);
    } else {
        progress::LiveScope live(progress::LiveKind::translate);  // counted only off the prewarm threads
        t = translator_(input);
        if (progress::log_live(live.elapsed_ms()) &&
            !progress::t_replay_thread) {
            std::fprintf(stderr, "SHADER-LIVE translate %s stage_hits=0 ms=%llu\n",
                         key.hex().c_str(),
                         static_cast<unsigned long long>(live.elapsed_ms()));
        }
    }
    t.cache_key = {key.lo, key.hi};
    if (!read_only_) {
        disk_.store(key, t);
        disk_.store_source(key, ShaderSource::from(input));
    }
    return t;
}

void ShaderCache::note_pipeline(const LatteTranslation& t, uint64_t pipeline_hash,
                                uint32_t blend_word,
                                std::span<const StreamDesc> streams) {
    if (read_only_ || (t.cache_key[0] == 0 && t.cache_key[1] == 0)) {
        return;  // not produced through the cache: cannot be replayed
    }
    PipelineRecord r;
    r.key = {t.cache_key[0], t.cache_key[1]};
    r.pipeline_hash = pipeline_hash;
    r.blend_word = blend_word;
    r.streams.assign(streams.begin(), streams.end());
    journal_.append(r);
}

void ShaderCache::note_pipeline_ext(const LatteTranslation& t,
                                    uint64_t pipeline_hash, uint32_t blend_word,
                                    std::span<const StreamDesc> streams,
                                    uint64_t format_pack, uint64_t raster_key,
                                    uint32_t mrt_masks,
                                    const std::array<uint32_t, 7>& mrt_blend) {
    if (read_only_ || (t.cache_key[0] == 0 && t.cache_key[1] == 0)) {
        return;
    }
    PipelineRecord r;
    r.key = {t.cache_key[0], t.cache_key[1]};
    r.pipeline_hash = pipeline_hash;
    r.blend_word = blend_word;
    r.streams.assign(streams.begin(), streams.end());
    r.format_pack = format_pack;
    r.raster_key = raster_key;
    r.mrt_masks = mrt_masks;
    r.mrt_blend = mrt_blend;
    plist::fill_ids(disk_.dir(), r);  // best effort; zero ids = unknown
    journal_ext_.append(r);
}

std::vector<PipelineRecord> ShaderCache::replay_records(std::string* status) {
    std::vector<std::vector<PipelineRecord>> sources;
    std::string note;
    const char* lp = std::getenv("NWIIU_PREWARM_LIST");
    if (lp != nullptr && lp[0] != '\0' && lp[0] != '0') {
        std::vector<PipelineRecord> list;
        plist::ListInfo info;
        const std::string why = plist::read_list(lp, list, &info);
        if (why.empty()) {
            note = "list ok entries=" + std::to_string(list.size());
            sources.push_back(std::move(list));
        } else {
            note = "list refused: " + why;
        }
    }
    // ext first: a record rewritten with its current key (S5) wins over the
    // stale legacy copy of the same pipeline (merge keeps the first).
    sources.push_back(journal_ext_.read());
    sources.push_back(journal_.read());
    auto merged = plist::merge(sources);
    auto filtered = plist::filter(merged, plist::gates_from_env());
    if (!note.empty()) {
        note += " merged=" + std::to_string(merged.size()) +
                " active=" + std::to_string(filtered.size());
    }
    if (status != nullptr) {
        *status = note;
    }
    return filtered;
}

PrewarmResult ShaderCache::prewarm(const BuildFn& build, unsigned threads,
                                   uint64_t deadline_ms, const std::atomic<bool>* cancel) {
    PrewarmResult result;
    std::string list_status;
    auto records = replay_records(&list_status);
    result.entries = records.size();
    plist::StageIndex stage_index;
    const bool have_index =
        stage_index.load(plist::StageIndex::path(disk_.dir()), stamp_);
    std::atomic<uint64_t> staged{0};
    if (!list_status.empty()) {
        std::fprintf(stderr, "SHADER-PREWARM-LIST %s stage_index=%zu\n",
                     list_status.c_str(), have_index ? stage_index.size() : size_t{0});
    }
    auto& c = progress::counters();
    if (records.empty()) {
        return result;
    }
    // Tiered prewarm (set_prewarm_priority): tier 1 first; the card's bar counts tier 1 only until
    // it is built, then the rest is added and the in-game badge takes over (replay_bg).
    size_t n_prio = 0;
    prio_total_.store(0, std::memory_order_relaxed);
    prio_finished_.store(false, std::memory_order_release);
    if (!prio_ids_.empty()) {
        n_prio = partition_priority(records, prio_ids_, plist::record_identity);
        if (n_prio == records.size()) n_prio = 0;  // everything is tier 1: no boundary
    }
    prio_total_.store(n_prio, std::memory_order_relaxed);
    c.replay_bg.store(false, std::memory_order_relaxed);
    c.replay_total.fetch_add(n_prio != 0 ? n_prio : records.size(), std::memory_order_relaxed);
    std::atomic<uint64_t> prio_done{0};
    const bool trace = [] {
        const char* v = std::getenv("NWIIU_SHADER_PREWARM_TRACE");
        return v != nullptr && v[0] == '1';
    }();
    struct Trace { uint32_t load_us = 0, build_us = 0, end_ms = 0; };
    std::vector<Trace> traces(trace ? records.size() : 0);
    std::atomic<uint64_t> busy_us{0};
    std::atomic<uint64_t> rekeyed{0};
    std::atomic<uint64_t> staged_cached{0};
    std::atomic<uint64_t> ps_exact{0}, unresolved_vs{0}, unresolved_ps{0},
        unresolved_legacy{0};
    std::mutex index_mutex;
    bool index_dirty = false;
    std::vector<PipelineRecord> updates;  // S5 (under index_mutex)
    const plist::PsCatalog* catalog = ps_catalog_.get();
    const uint64_t start = progress::now_ms();
    // NWIIU_PREWARM_TAIL_HOLD=0 opts out of the tail guard (default on).
    const bool tail_hold_enabled = [] {
        const char* v = std::getenv("NWIIU_PREWARM_TAIL_HOLD");
        return v == nullptr || v[0] != '0';
    }();
    // NWIIU_PREWARM_TAIL_SLOW_MS=N (test aid, default 0): every tail record (after tier 1) takes N ms
    // longer, to rehearse a slow machine whose background tail outlasts the first room change.
    const uint64_t tail_slow_ms = [] {
        const char* v = std::getenv("NWIIU_PREWARM_TAIL_SLOW_MS");
        return v != nullptr ? std::strtoull(v, nullptr, 10) : 0ull;
    }();
    std::atomic<size_t> next{0};
    std::atomic<uint64_t> built{0}, skipped{0}, failed{0}, deadline_skipped{0}, cancelled{0};
    std::atomic<uint64_t> us_load{0}, us_build{0}, us_staged{0};
    const auto elapsed_us = [](std::chrono::steady_clock::time_point since) {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                         std::chrono::steady_clock::now() - since).count());
    };
    const auto worker = [&] {
        const bool was_replay = progress::t_replay_thread;
        progress::t_replay_thread = true;
        for (;;) {
            const size_t i = next.fetch_add(1);
            if (i >= records.size()) {
                progress::t_replay_thread = was_replay;
                return;
            }
            const auto& r = records[i];
            if (tail_slow_ms != 0 && n_prio != 0 && i >= n_prio) {
                std::this_thread::sleep_for(std::chrono::milliseconds(tail_slow_ms));
            }
            const auto rec_start = std::chrono::steady_clock::now();
            uint64_t rec_load_us = 0, rec_build_us = 0;
            if (cancel != nullptr && cancel->load(std::memory_order_acquire)) {
                skipped.fetch_add(1);
                cancelled.fetch_add(1);
            } else if (deadline_ms != 0 && progress::now_ms() - start > deadline_ms) {
                skipped.fetch_add(1);
                deadline_skipped.fetch_add(1);
            } else {
                try {
                    LatteTranslation t;
                    ShaderSource src;
                    const auto load_start = std::chrono::steady_clock::now();
                    bool was_staged = false;
                    // A legacy src blob (no cube sidecar) under NWIIU_CUBE does not
                    // know its cube mask: rekeying or translating from it could build
                    // the wrong PS for this pipeline, so it only counts when the
                    // mask is recovered from the record's pipeline hash.
                    bool have_src = disk_.load_source(r.key, src);
                    if (have_src && !src.has_cube) {  // legacy blob: the pipeline hash proves the mask
                        if (const auto c = plist::recover_cube(src, r.pipeline_hash)) {
                            src.ps_cube_mask = *c;
                            src.has_cube = true;
                        }
                    }
                    have_src = have_src && (src.has_cube || !latte_cube_enabled());
                    const auto plan = plan_prewarm_record(
                        r.key, have_src,
                        have_src ? content_key(src.input(), stamp_) : ShaderKey{});
                    PipelineRecord rec = r;
                    rec.key = plan.key;
                    if (plan.rekeyed) rekeyed.fetch_add(1);
                    if (have_src && (plan.rekeyed || (rec.ps_full == ShaderKey{} && src.has_cube))) {
                        // S5: write the record back with its current key + ids
                        PipelineRecord fixed = rec;
                        bool filled = false;
                        try {
                            const auto inputs = latte_vertex_inputs(src.fetch_program, src.vs_regs);
                            fixed.vs_id = vs_stage_id(src.vs_program, src.vs_regs, vertex_signature(inputs));
                            fixed.ps_id = ps_stage_id(src.ps_program);
                            if (src.has_cube) {
                                fixed.ps_full = ps_stage_full_id(src.ps_program, src.ps_regs, src.ps_cube_mask);
                                fixed.ps_cube = src.ps_cube_mask;
                            }
                            filled = true;
                        } catch (const std::exception&) {
                            fixed.vs_id = r.vs_id;  // ids unknown: keep the stored ones
                            fixed.ps_id = r.ps_id;
                        }
                        if (plan.rekeyed || filled) {
                            std::lock_guard lock(index_mutex);
                            updates.push_back(std::move(fixed));
                        }
                    }
                    bool have = disk_.load(rec.key, t) == ShaderDiskCache::Load::hit;
                    if (!have && have_src) {
                        t = this->build(src.input(), rec.key);
                        t.cache_key = {rec.key.lo, rec.key.hi};
                        if (!read_only_) {
                            disk_.store(rec.key, t);
                        }
                        have = true;
                    }
                    // csshaderlist task 3: an earlier launch assembled this exact pair (same
                    // record key, same VS and PS stage keys): load it whole instead of loading
                    // two stages and assembling again.
                    if (!have && have_index && !(r.vs_id == ShaderKey{}) &&
                        !(r.ps_full == ShaderKey{})) {
                        const auto known_vk = stage_index.vs(r.vs_id);
                        std::optional<ShaderKey> known_pk;
                        {
                            std::lock_guard lock(index_mutex);
                            known_pk = stage_index.psf(r.ps_full);
                        }
                        if (known_vk && known_pk &&
                            disk_.load(staged_pair_key(r.key, *known_vk, *known_pk, stamp_), t) ==
                                ShaderDiskCache::Load::hit) {
                            t.cache_key = {r.key.lo, r.key.hi};
                            have = true;
                            was_staged = true;
                            staged.fetch_add(1);
                            staged_cached.fetch_add(1);
                        }
                    }
                    if (!have && have_index && !(r.vs_id == ShaderKey{}) &&
                        !(r.ps_id == ShaderKey{})) {
                        // No translation and no source blob (e.g. a journal from
                        // another box, a shipped list): assemble the pair from the
                        // scan's stages. The VS is exact by vs_id. The PS is exact
                        // by ps_full (program + gate-relevant regs + cube); a record
                        // without it resolves by ps_id only when no PS-register gate
                        // is on (else the stage could be another variant's code).
                        LatteStage vs, ps;
                        const auto vk = stage_index.vs(r.vs_id);
                        const bool vs_ok =
                            vk && disk_.load_stage(*vk, vs) == ShaderDiskCache::Load::hit;
                        std::optional<ShaderKey> pk;
                        bool exact_new = false;
                        if (!vs_ok) {
                            unresolved_vs.fetch_add(1);
                        } else if (!(r.ps_full == ShaderKey{})) {
                            {
                                std::lock_guard lock(index_mutex);
                                pk = stage_index.psf(r.ps_full);
                            }
                            if (!pk && catalog != nullptr) {
                                if (const auto* v = plist::match_ps(*catalog, r.ps_id,
                                                                    r.ps_full, r.ps_cube)) {
                                    const ShaderKey key =
                                        ps_stage_key(v->program, stamp_, v->regs, r.ps_cube);
                                    if (disk_.load_stage(key, ps) != ShaderDiskCache::Load::hit) {
                                        ps = stages_.pixel(v->program, v->regs, r.ps_cube);
                                        if (!read_only_) disk_.store_stage(key, ps);
                                    }
                                    std::lock_guard lock(index_mutex);
                                    stage_index.set_psf(r.ps_full, key);
                                    index_dirty = true;
                                    pk = key;
                                    exact_new = true;
                                }
                            }
                            if (!pk) unresolved_ps.fetch_add(1);
                        } else if (!ps_stage_needs_regs()) {
                            pk = stage_index.ps(r.ps_id);
                            if (!pk) unresolved_ps.fetch_add(1);
                        } else {
                            unresolved_legacy.fetch_add(1);
                        }
                        if (vs_ok && pk &&
                            (exact_new ||
                             disk_.load_stage(*pk, ps) == ShaderDiskCache::Load::hit)) {
                            t = assemble_latte(std::move(vs), std::move(ps), {});
                            t.cache_key = {r.key.lo, r.key.hi};
                            if (!read_only_) {  // next launch loads the assembled pair whole
                                disk_.store(staged_pair_key(r.key, *vk, *pk, stamp_), t);
                            }
                            have = true;
                            staged.fetch_add(1);
                            was_staged = true;
                            if (exact_new) ps_exact.fetch_add(1);
                        }
                    }
                    rec_load_us = elapsed_us(load_start);
                    us_load.fetch_add(rec_load_us, std::memory_order_relaxed);
                    if (!have) {
                        skipped.fetch_add(1);
                    } else if (!build) {
                        built.fetch_add(1);
                    } else {
                        const auto build_start = std::chrono::steady_clock::now();
                        const bool ok = build(rec, t);
                        rec_build_us = elapsed_us(build_start);
                        (was_staged ? us_staged : us_build)
                            .fetch_add(rec_build_us, std::memory_order_relaxed);
                        if (ok) {
                            built.fetch_add(1);
                        } else {
                            failed.fetch_add(1);
                        }
                    }
                } catch (const std::exception& e) {
                    std::fprintf(stderr, "SHADER-PREWARM entry %zu failed: %s\n",
                                 i, e.what());
                    failed.fetch_add(1);
                }
            }
            c.replay_done.fetch_add(1, std::memory_order_relaxed);
            if (trace) {
                busy_us.fetch_add(elapsed_us(rec_start), std::memory_order_relaxed);
                traces[i] = {static_cast<uint32_t>(rec_load_us), static_cast<uint32_t>(rec_build_us),
                             static_cast<uint32_t>(progress::now_ms() - start)};
            }
            if (i < n_prio && prio_done.fetch_add(1) + 1 == n_prio) {
                c.replay_bg.store(true, std::memory_order_relaxed);
                c.replay_total.fetch_add(records.size() - n_prio, std::memory_order_relaxed);
                if (tail_hold_enabled) {
                    tail_pending_.store(true, std::memory_order_release);
                    c.tail_hold_possible.store(true, std::memory_order_relaxed);
                }
                prio_finished_.store(true, std::memory_order_release);
                std::fprintf(stderr, "SHADER-PREWARM-PRIORITY tier1=%zu of %zu done at %llu ms\n",
                             n_prio, records.size(),
                             static_cast<unsigned long long>(progress::now_ms() - start));
            }
        }
    };
    const unsigned n = std::max(1u, threads != 0 ? threads : default_threads());
    std::vector<std::thread> pool;
    for (unsigned i = 1; i < n; ++i) {
        pool.emplace_back(worker);
    }
    worker();
    for (auto& t : pool) {
        t.join();
    }
    {   // the tail is over (done, skipped or cancelled): release every on-demand hold
        std::lock_guard lock(tail_mutex_);
        tail_pending_.store(false, std::memory_order_release);
        c.tail_hold_possible.store(false, std::memory_order_relaxed);
    }
    tail_cv_.notify_all();
    if (trace) {
        const uint64_t wall = std::max<uint64_t>(progress::now_ms() - start, 1);
        std::vector<uint32_t> ld, bd, ends;
        for (const auto& t : traces) {
            ld.push_back(t.load_us);
            if (t.build_us != 0) bd.push_back(t.build_us);
            ends.push_back(t.end_ms);
        }
        const auto pct = [](std::vector<uint32_t> v, double q) -> double {
            if (v.empty()) return 0.0;
            std::sort(v.begin(), v.end());
            return v[static_cast<size_t>(q * static_cast<double>(v.size() - 1))] / 1000.0;
        };
        std::fprintf(stderr,
                     "SHADER-PREWARM-TRACE threads=%u records=%zu wall_ms=%llu busy_ms=%llu util=%.2f "
                     "load_ms_p50=%.2f load_ms_p90=%.2f load_ms_max=%.2f build_ms_p50=%.2f build_ms_p90=%.2f "
                     "build_ms_p99=%.2f build_ms_max=%.2f t50_ms=%.0f t90_ms=%.0f t99_ms=%.0f\n",
                     n, records.size(), static_cast<unsigned long long>(wall),
                     static_cast<unsigned long long>(busy_us.load() / 1000),
                     static_cast<double>(busy_us.load()) / 1000.0 / (static_cast<double>(n) * static_cast<double>(wall)),
                     pct(ld, 0.5), pct(ld, 0.9), pct(ld, 1.0), pct(bd, 0.5), pct(bd, 0.9), pct(bd, 0.99),
                     pct(bd, 1.0), pct(ends, 0.5) * 1000.0, pct(ends, 0.9) * 1000.0, pct(ends, 0.99) * 1000.0);
    }
    result.built = built;
    result.skipped = skipped;
    result.failed = failed;
    result.staged = staged;
    result.ps_exact = ps_exact;
    result.staged_cached = staged_cached;
    result.unresolved_vs = unresolved_vs;
    result.unresolved_ps = unresolved_ps;
    result.unresolved_legacy = unresolved_legacy;
    result.deadline_skipped = deadline_skipped;
    result.cancelled = cancelled;
    result.us_load = us_load;
    result.us_build = us_build;
    result.us_staged = us_staged;
    if (index_dirty && !read_only_) {
        stage_index.save(plist::StageIndex::path(disk_.dir()), stamp_);
    }
    result.rekeyed = rekeyed;
    if (!updates.empty() && !read_only_ && journal_rewrite_enabled()) {
        journal_ext_.rewrite(updates);
        result.rewritten = updates.size();
        std::fprintf(stderr, "SHADER-JOURNAL-REWRITE records=%zu (re-keyed or ids filled)\n",
                     updates.size());
    }
    if (rekeyed.load() != 0) {
        std::fprintf(stderr, "SHADER-PREWARM-REKEY rekeyed=%llu (journal written under other gates)\n",
                     static_cast<unsigned long long>(rekeyed.load()));
    }
    if (!list_status.empty()) {
        std::fprintf(stderr, "SHADER-PREWARM-LIST built=%llu staged=%llu skipped=%llu failed=%llu "
                     "ps_exact=%llu unresolved_vs=%llu unresolved_ps=%llu unresolved_legacy=%llu "
                     "staged_cached=%llu ms_load=%llu ms_build=%llu ms_build_staged=%llu deadline_skipped=%llu cancelled=%llu\n",
                     static_cast<unsigned long long>(result.built),
                     static_cast<unsigned long long>(result.staged),
                     static_cast<unsigned long long>(result.skipped),
                     static_cast<unsigned long long>(result.failed),
                     static_cast<unsigned long long>(result.ps_exact),
                     static_cast<unsigned long long>(result.unresolved_vs),
                     static_cast<unsigned long long>(result.unresolved_ps),
                     static_cast<unsigned long long>(result.unresolved_legacy),
                     static_cast<unsigned long long>(result.staged_cached),
                     static_cast<unsigned long long>(result.us_load / 1000),
                     static_cast<unsigned long long>(result.us_build / 1000),
                     static_cast<unsigned long long>(result.us_staged / 1000),
                     static_cast<unsigned long long>(result.deadline_skipped),
                     static_cast<unsigned long long>(result.cancelled));
    }
    return result;
}

}  // namespace nwii::runtime::shcache
