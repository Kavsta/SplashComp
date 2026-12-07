#include "runtime/pipeline_list.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <tuple>
#include <sstream>
#include <unistd.h>

namespace nwii::runtime::plist {

using shcache::PipelineRecord;
using shcache::ShaderKey;

namespace {

constexpr uint32_t kListMagic = 0x4C50574Eu;  // "NWPL"
constexpr uint32_t kSigMagic = 0x4753574Eu;   // "NWSG"

bool env_on(const char* name) {
    const char* v = std::getenv(name);
    return v != nullptr && v[0] != '\0' && v[0] != '0';
}

template <typename T>
void put(std::vector<uint8_t>& out, T v) {
    const auto* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof(T));
}

struct Cursor {
    std::span<const uint8_t> b;
    size_t pos = 0;
    bool bad = false;
    template <typename T>
    T get() {
        T v{};
        if (bad || sizeof(T) > b.size() - pos) {
            bad = true;
            return v;
        }
        std::memcpy(&v, b.data() + pos, sizeof(T));
        pos += sizeof(T);
        return v;
    }
};

bool write_atomic(const std::filesystem::path& file, const std::vector<uint8_t>& bytes) {
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    // unique per writer (two threads saving the same index must not share a temp file)
    static std::atomic<uint64_t> counter{0};
    const auto tmp = file.string() + ".tmp" + std::to_string(::getpid()) + "_" + std::to_string(counter.fetch_add(1));
    bool ok = false;
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (out) {
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            ok = static_cast<bool>(out.flush());
        }
    }
    if (ok) {
        std::filesystem::rename(tmp, file, ec);
        ok = !ec;
    }
    if (!ok) std::filesystem::remove(tmp, ec);  // a full disk leaves no partial temp files behind
    return ok;
}

bool read_all(const std::filesystem::path& file, std::vector<uint8_t>& out) {
    std::ifstream in(file, std::ios::binary | std::ios::ate);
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

bool parse_hex_key(std::string_view s, ShaderKey& k) {
    if (s.size() != 32) {
        return false;
    }
    for (char c : s) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    const std::string text(s);
    k.hi = std::strtoull(text.substr(0, 16).c_str(), nullptr, 16);
    k.lo = std::strtoull(text.substr(16).c_str(), nullptr, 16);
    return true;
}

bool zero(const ShaderKey& k) { return k.lo == 0 && k.hi == 0; }

}  // namespace

// ------------------------------------------------------------------- gates

Gates gates_from_env() {
    return {env_on("NWIIU_RASTER_STATE"), env_on("NWIIU_RT_FORMATS")};
}

std::optional<Gates> parse_gates(std::string_view text) {
    Gates g;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t end = text.find(',', pos);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        const auto tok = text.substr(pos, end - pos);
        if (tok == "all") {
            g = {true, true};
        } else if (tok == "raster") {
            g.raster = true;
        } else if (tok == "formats") {
            g.formats = true;
        } else if (!tok.empty() && tok != "none") {
            return std::nullopt;
        }
        pos = end + 1;
    }
    return g;
}

bool allowed(const PipelineRecord& r, const Gates& g) {
    return (r.raster_key == 0 || g.raster) && (r.format_pack == 0 || g.formats);
}

std::vector<PipelineRecord> filter(std::vector<PipelineRecord> records, const Gates& g) {
    records.erase(std::remove_if(records.begin(), records.end(),
                                 [&](const PipelineRecord& r) { return !allowed(r, g); }),
                  records.end());
    return records;
}

namespace {
std::vector<uint8_t> identity_bytes(const PipelineRecord& r) {
    PipelineRecord id = r;
    id.vs_id = {};
    id.ps_id = {};
    id.ps_full = {};
    id.ps_cube = 0;
    id.key = {};
    return shcache::serialize_record_ext(id);
}
}  // namespace

uint64_t record_identity(const PipelineRecord& r) {
    const auto bytes = identity_bytes(r);
    uint64_t h = 0xcbf29ce484222325ull;  // FNV-1a
    for (const uint8_t b : bytes) {
        h = (h ^ b) * 0x100000001b3ull;
    }
    return h;
}

std::string serialize_priority(const PriorityTags& tags) {
    std::string out = "NWPR 1\n";
    for (const auto& [tag, ids_in] : tags) {
        std::vector<uint64_t> ids = ids_in;
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        out += "T " + tag;
        char buf[20];
        for (const uint64_t id : ids) {
            std::snprintf(buf, sizeof buf, " %016llx", static_cast<unsigned long long>(id));
            out += buf;
        }
        out += "\n";
    }
    return out;
}

std::string parse_priority(std::string_view text, PriorityTags& out) {
    out.clear();
    size_t pos = 0;
    bool header = false;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        const std::string line(text.substr(pos, end - pos));
        pos = end + 1;
        if (line.empty()) continue;
        std::istringstream in(line);
        std::string word;
        in >> word;
        if (!header) {
            std::string ver;
            in >> ver;
            if (word != "NWPR" || ver != "1") return "not a priority file (header NWPR 1)";
            header = true;
            continue;
        }
        if (word != "T") return "unknown line: " + line.substr(0, 24);
        std::string tag;
        if (!(in >> tag)) return "T line without a tag";
        if (out.count(tag) != 0) return "duplicate tag " + tag;
        auto& ids = out[tag];
        std::string hex;
        while (in >> hex) {
            if (hex.size() != 16) return "bad id in tag " + tag;
            char* stop = nullptr;
            const uint64_t v = std::strtoull(hex.c_str(), &stop, 16);
            if (stop == nullptr || *stop != '\0') return "bad id in tag " + tag;
            ids.push_back(v);
        }
    }
    if (!header) return "empty priority file";
    return {};
}

std::string read_priority(const std::filesystem::path& file, PriorityTags& out) {
    std::ifstream f(file, std::ios::binary);
    if (!f) {
        out.clear();
        return "cannot open " + file.string();
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    return parse_priority(ss.str(), out);
}

bool write_priority(const std::filesystem::path& file, const PriorityTags& tags) {
    const auto text = serialize_priority(tags);  // no checksum: a cut file could lose whole tags, so replace atomically
    return write_atomic(file, std::vector<uint8_t>(text.begin(), text.end()));
}

std::string save_key_value(std::string_view text, std::string_view key) {
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(pos, end - pos);
        pos = end + 1;
        if (line.size() > key.size() && line.compare(0, key.size(), key) == 0 && line[key.size()] == '=') {
            std::string_view v = line.substr(key.size() + 1);
            while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.remove_suffix(1);
            return std::string(v);
        }
    }
    return {};
}

std::string room_tag(std::string_view room_name) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (const char ch : room_name) {
        h ^= static_cast<unsigned char>(ch);
        h *= 0x100000001b3ull;
    }
    char buf[20];
    std::snprintf(buf, sizeof buf, "r%016llx", static_cast<unsigned long long>(h));
    return buf;
}

std::string resume_tag_from_save_root(const std::filesystem::path& save_root, std::string* why) {
    const auto fail = [&](const char* m) {
        if (why != nullptr) *why = m;
        return std::string();
    };
    if (save_root.empty()) return fail("no save root");
    std::error_code ec;
    std::vector<std::filesystem::path> slots;
    slots.push_back(save_root / "slot-1");
    std::vector<std::filesystem::path> others;
    for (std::filesystem::directory_iterator it(save_root, ec), end; !ec && it != end; it.increment(ec)) {
        const auto name = it->path().filename().string();
        if (name.rfind("slot-", 0) == 0 && name != "slot-1") others.push_back(it->path());
    }
    std::sort(others.begin(), others.end());
    slots.insert(slots.end(), others.begin(), others.end());
    for (const auto& slot : slots) {
        std::ifstream f(slot / "data00.bin", std::ios::binary);
        if (!f) continue;
        std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (text.size() > (4u << 20)) text.resize(4u << 20);
        auto tag = save_key_value(text, "map_name");
        if (!tag.empty()) return tag;
    }
    return fail("no save with a resume room");
}

size_t prune_priority(PriorityTags& tags, const std::vector<PipelineRecord>& list) {
    std::set<uint64_t> in_list;
    for (const auto& r : list) in_list.insert(record_identity(r));
    size_t dropped = 0;
    for (auto it = tags.begin(); it != tags.end();) {
        auto& ids = it->second;
        const size_t before = ids.size();
        ids.erase(std::remove_if(ids.begin(), ids.end(), [&](uint64_t id) { return in_list.count(id) == 0; }),
                  ids.end());
        dropped += before - ids.size();
        it = ids.empty() ? tags.erase(it) : std::next(it);
    }
    return dropped;
}

std::string priority_tag_from_spec(std::string_view spec, std::string* why,
                                   const std::filesystem::path& save_root) {
    const auto fail = [&](const char* m) {
        if (why != nullptr) *why = m;
        return std::string();
    };
    std::string tag;
    if (spec == "auto") {
        const auto room = resume_tag_from_save_root(save_root, why);
        if (room.empty()) return room;
        tag = room_tag(room);
    } else if (spec.substr(0, 5) == "save:") {
        const auto rest = spec.substr(5);
        const size_t colon = rest.rfind(':');
        if (colon == std::string_view::npos || colon == 0 || colon + 1 >= rest.size()) {
            return fail("save spec is save:<file>:<key>");
        }
        std::ifstream f(std::string(rest.substr(0, colon)), std::ios::binary);
        if (!f) return fail("save file not readable");
        std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (text.size() > (4u << 20)) text.resize(4u << 20);
        tag = save_key_value(text, rest.substr(colon + 1));
        if (tag.empty()) return fail("key not in the save");
    } else {
        tag = std::string(spec);
    }
    for (const char ch : tag) {
        if (std::isspace(static_cast<unsigned char>(ch)) != 0) return fail("tag has whitespace");
    }
    if (tag.empty()) return fail("empty tag");
    return tag;
}

PrioritySelection select_priority(std::string_view spec, const std::filesystem::path& list,
                                  const std::filesystem::path& file,
                                  const std::filesystem::path& save_root) {
    PrioritySelection out;
    out.tag = priority_tag_from_spec(spec, &out.why, save_root);
    if (out.tag.empty()) return out;
    auto path = file;
    if (path.empty()) {
        path = list;
        path.replace_extension(".nwpr");
    }
    PriorityTags tags;
    if (auto err = read_priority(path, tags); !err.empty()) {
        out.why = std::move(err);
        return out;
    }
    const auto it = tags.find(out.tag);
    if (it == tags.end() || it->second.empty()) {
        out.why = "tag not in file";
        return out;
    }
    out.ids = it->second;
    out.on = true;
    return out;
}

std::vector<uint64_t> priority_ids(const std::vector<PipelineRecord>& journal,
                                   const std::vector<PipelineRecord>& list) {
    std::set<uint64_t> in_list;
    for (const auto& r : list) in_list.insert(record_identity(r));
    std::set<uint64_t> got;
    for (const auto& r : journal) {
        const uint64_t id = record_identity(r);
        if (in_list.count(id) != 0) got.insert(id);
    }
    return {got.begin(), got.end()};
}

std::vector<PipelineRecord> merge(const std::vector<std::vector<PipelineRecord>>& sources) {
    std::vector<PipelineRecord> out;
    std::map<std::vector<uint8_t>, size_t> index;
    for (const auto& list : sources) {
        for (const auto& r : list) {
            // identity = the extended payload without the ids and without the
            // translation key: the pipeline hash is a content hash of the
            // shader words (translator-stamp free), while the key changes with
            // every translator edit, so the same pipeline seen by two builds
            // is one entry (the first key is kept; the ids resolve the rest).
            const auto bytes = identity_bytes(r);
            const auto [it, inserted] = index.emplace(bytes, out.size());
            if (inserted) {
                out.push_back(r);
            } else {
                auto& have = out[it->second];
                if (zero(have.vs_id) && zero(have.ps_id)) {
                    have.vs_id = r.vs_id;
                    have.ps_id = r.ps_id;
                }
                if (zero(have.ps_full) && !zero(r.ps_full)) {  // csshaderlist
                    have.ps_full = r.ps_full;
                    have.ps_cube = r.ps_cube;
                }
            }
        }
    }
    return out;
}

std::vector<PipelineRecord> merge_canonical(const std::vector<std::vector<PipelineRecord>>& fresh,
                                            const std::vector<std::vector<PipelineRecord>>& older) {
    const auto flat_sorted = [](const std::vector<std::vector<PipelineRecord>>& sources) {
        std::vector<std::pair<std::vector<uint8_t>, const PipelineRecord*>> keyed;
        for (const auto& list : sources) {
            for (const auto& r : list) keyed.emplace_back(shcache::serialize_record_ext(r), &r);
        }
        std::sort(keyed.begin(), keyed.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<PipelineRecord> out;
        out.reserve(keyed.size());
        for (const auto& [bytes, r] : keyed) out.push_back(*r);
        return out;
    };
    auto merged = merge({flat_sorted(fresh), flat_sorted(older)});
    std::vector<std::pair<std::vector<uint8_t>, size_t>> order;
    order.reserve(merged.size());
    for (size_t i = 0; i < merged.size(); ++i) order.emplace_back(identity_bytes(merged[i]), i);
    std::sort(order.begin(), order.end());
    std::vector<PipelineRecord> out;
    out.reserve(merged.size());
    for (const auto& [bytes, i] : order) out.push_back(std::move(merged[i]));
    return out;
}

// -------------------------------------------------------------------- list

std::vector<uint8_t> serialize_list(const std::vector<PipelineRecord>& records,
                                    const Gates& built_for) {
    std::vector<uint8_t> body;
    for (const auto& r : records) {
        const auto payload = shcache::serialize_record_ext(r);
        put<uint32_t>(body, static_cast<uint32_t>(payload.size()));
        body.insert(body.end(), payload.begin(), payload.end());
    }
    std::vector<uint8_t> out;
    put<uint32_t>(out, kListMagic);
    put<uint32_t>(out, kListVersion);
    put<uint32_t>(out, kPipelineKeyVersion);
    put<uint32_t>(out, shcache::kFormatVersion);
    put<uint32_t>(out, built_for.bits());
    put<uint64_t>(out, records.size());
    put<uint64_t>(out, body.size());
    put<uint64_t>(out, shcache::fnv64(body.data(), body.size()));
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

std::string parse_list(std::span<const uint8_t> bytes, std::vector<PipelineRecord>& out,
                       ListInfo* info) {
    Cursor c{bytes};
    if (c.get<uint32_t>() != kListMagic || c.bad) {
        return "not a pipeline list";
    }
    ListInfo li;
    li.list_version = c.get<uint32_t>();
    li.key_version = c.get<uint32_t>();
    li.format_version = c.get<uint32_t>();
    li.gate_bits = c.get<uint32_t>();
    li.count = c.get<uint64_t>();
    const uint64_t body_size = c.get<uint64_t>();
    const uint64_t sum = c.get<uint64_t>();
    if (c.bad) {
        return "truncated header";
    }
    if (info != nullptr) {
        *info = li;
    }
    if (li.list_version != kListVersion) {
        return "list version " + std::to_string(li.list_version) + " != " +
               std::to_string(kListVersion);
    }
    if (li.key_version != kPipelineKeyVersion) {
        return "pipeline key version " + std::to_string(li.key_version) + " != " +
               std::to_string(kPipelineKeyVersion);
    }
    if (li.format_version != shcache::kFormatVersion) {
        return "shader cache format " + std::to_string(li.format_version) + " != " +
               std::to_string(shcache::kFormatVersion);
    }
    if (body_size != bytes.size() - c.pos) {
        return "truncated body";
    }
    const auto body = bytes.subspan(c.pos);
    if (shcache::fnv64(body.data(), body.size()) != sum) {
        return "checksum mismatch";
    }
    std::vector<PipelineRecord> records;
    Cursor b{body};
    while (b.pos < body.size()) {
        const uint32_t len = b.get<uint32_t>();
        if (b.bad || len > body.size() - b.pos) {
            return "damaged record frame";
        }
        PipelineRecord r;
        if (!shcache::parse_record_ext(body.subspan(b.pos, len), r)) {
            return "damaged record";
        }
        b.pos += len;
        records.push_back(std::move(r));
    }
    if (records.size() != li.count) {
        return "record count mismatch";
    }
    out = std::move(records);
    return {};
}

bool write_list(const std::filesystem::path& file, const std::vector<PipelineRecord>& records,
                const Gates& g) {
    return write_atomic(file, serialize_list(records, g));
}

std::string read_list(const std::filesystem::path& file, std::vector<PipelineRecord>& out,
                      ListInfo* info) {
    std::vector<uint8_t> bytes;
    if (!read_all(file, bytes)) {
        return "cannot read " + file.string();
    }
    return parse_list(bytes, out, info);
}

// ------------------------------------------------------------- cache dir

namespace {
constexpr uint64_t kFnvBasis = 1469598103934665603ull, kFnvPrime = 1099511628211ull;
uint64_t be_word(const std::vector<uint8_t>& p, size_t i) {
    return (uint64_t{p[i]} << 24) | (uint64_t{p[i + 1]} << 16) | (uint64_t{p[i + 2]} << 8) | p[i + 3];
}
// one program as the renderer hashes it: register words, size, BE program words
void mix_program(uint64_t& h, const std::vector<uint32_t>& regs, const std::vector<uint8_t>& prog) {
    const auto mix = [&h](uint64_t v) { h = (h ^ v) * kFnvPrime; };
    for (const uint32_t w : regs) mix(w);
    mix(static_cast<uint32_t>(prog.size()));
    for (size_t i = 0; i + 4 <= prog.size() && i < 0x10000; i += 4) mix(be_word(prog, i));
}
uint64_t mix64(uint64_t h, uint64_t v) {  // = gx2_draw_prep.h mix64 (checked in shader_list_test)
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 32;
    return h;
}
}  // namespace

std::optional<uint32_t> recover_cube(const shcache::ShaderSource& src, uint64_t pipeline_hash) {
    if (src.vs_regs.size() != 0xD0 / 4 || src.ps_regs.size() != 0xA4 / 4) {
        return std::nullopt;  // not a descriptor-read blob
    }
    // shader memo form
    uint64_t vs = kFnvBasis, ps = kFnvBasis, fs = kFnvBasis;
    mix_program(vs, src.vs_regs, src.vs_program);
    mix_program(ps, src.ps_regs, src.ps_program);
    mix_program(fs, {}, src.fetch_program);
    uint64_t combined = 0x9AE16A3B2F90404Full;
    combined = mix64(combined, vs);
    combined = mix64(combined, ps);
    combined = mix64(combined, fs);
    if (combined == pipeline_hash) return 0u;
    constexpr uint64_t kPrimeInverse = 0xCE965057AFF6957Bull;  // kFnvPrime^-1 mod 2^64
    static_assert(kFnvPrime * kPrimeInverse == 1);
    const uint64_t cube = (pipeline_hash * kPrimeInverse) ^ combined;
    if (cube != 0 && cube < 0x10000) return static_cast<uint32_t>(cube);
    // legacy whole-triple form (shader memo off): FNV seeded with the cube
    // mask, not invertible, so masks of the first 8 texture slots are tried.
    for (uint32_t c = 0; c < 0x100; ++c) {
        uint64_t h = (kFnvBasis ^ c) * kFnvPrime;
        mix_program(h, src.vs_regs, src.vs_program);
        mix_program(h, src.ps_regs, src.ps_program);
        mix_program(h, {}, src.fetch_program);
        if (h == pipeline_hash) return c;
    }
    return std::nullopt;
}

bool fill_ids(const std::filesystem::path& cache_dir, PipelineRecord& r, bool recompute) {
    if (!recompute && !zero(r.vs_id) && !zero(r.ps_id) && !zero(r.ps_full)) {
        return true;
    }
    try {
        shcache::ShaderDiskCache disk(cache_dir);
        shcache::ShaderSource src;
        if (!disk.has_source(r.key) || !disk.load_source(r.key, src)) {
            return false;
        }
        const auto inputs = latte_vertex_inputs(src.fetch_program, src.vs_regs);
        const auto sig = shcache::vertex_signature(inputs);
        r.vs_id = shcache::vs_stage_id(src.vs_program, src.vs_regs, sig);
        r.ps_id = shcache::ps_stage_id(src.ps_program);
        if (!src.has_cube) {  // legacy blob: the pipeline hash proves the cube mask
            if (const auto c = recover_cube(src, r.pipeline_hash)) {
                src.ps_cube_mask = *c;
                src.has_cube = true;
            }
        }
        if (src.has_cube) {  // still unknown: ps_full stays zero
            r.ps_full = shcache::ps_stage_full_id(src.ps_program, src.ps_regs, src.ps_cube_mask);
            r.ps_cube = src.ps_cube_mask;
        }
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool fill_ids_any(const std::vector<std::filesystem::path>& dirs, PipelineRecord& r,
                  bool recompute) {
    for (const auto& d : dirs) {
        if (!recompute && !zero(r.ps_full)) {
            break;
        }
        PipelineRecord probe = r;
        if (fill_ids(d, probe, recompute) && !zero(probe.ps_full)) {
            r = std::move(probe);
            if (recompute) {
                break;
            }
        }
    }
    return !zero(r.ps_full);
}

HarvestIds resolve_harvest_ids(std::vector<PipelineRecord>& recs, size_t own_dir,
                               const std::vector<std::filesystem::path>& dirs, bool drop_unresolved) {
    HarvestIds out;
    std::vector<PipelineRecord> kept;
    kept.reserve(recs.size());
    for (auto& r : recs) {
        bool found = own_dir < dirs.size() && fill_ids(dirs[own_dir], r, true);
        if (found) {
            ++out.own;
        } else {  // the first other dir holding the src blob (stored ids do not count)
            for (size_t d = 0; d < dirs.size() && !found; ++d) {
                PipelineRecord probe = r;
                if (d != own_dir && fill_ids(dirs[d], probe, true)) {
                    r = std::move(probe);
                    found = true;
                    ++out.cross;
                }
            }
        }
        // no src blob anywhere, or a legacy blob whose cube mask cannot be proven (ps_full unknown):
        // the exact PS identity of the record is unknowable
        if (!found || zero(r.ps_full)) {
            ++out.unresolved;
            if (drop_unresolved) {
                ++out.dropped;
                continue;
            }
        }
        kept.push_back(std::move(r));
    }
    recs = std::move(kept);
    return out;
}

std::vector<PipelineRecord> read_cache_dir(const std::filesystem::path& dir, bool recompute) {
    shcache::PipelineJournal legacy(dir / "pipelines.nwj");
    shcache::PipelineJournal ext(dir / "pipelines2.nwj", true);
    auto records = merge({legacy.read(), ext.read()});
    for (auto& r : records) {
        fill_ids(dir, r, recompute);
    }
    return records;
}

// ------------------------------------------------------------- stage index

void StageIndex::set_ps(const ShaderKey& id, const ShaderKey& stage) { ps_[id] = stage; }
void StageIndex::set_vs(const ShaderKey& id, const ShaderKey& stage) { vs_[id] = stage; }
std::optional<ShaderKey> StageIndex::ps(const ShaderKey& id) const {
    const auto it = ps_.find(id);
    return it == ps_.end() ? std::nullopt : std::optional<ShaderKey>(it->second);
}
std::optional<ShaderKey> StageIndex::vs(const ShaderKey& id) const {
    const auto it = vs_.find(id);
    return it == vs_.end() ? std::nullopt : std::optional<ShaderKey>(it->second);
}
namespace {
std::vector<ShaderKey> distinct_values(std::initializer_list<const std::map<ShaderKey, ShaderKey>*> maps) {
    std::set<ShaderKey> seen;
    for (const auto* m : maps)
        for (const auto& [id, stage] : *m) seen.insert(stage);
    return {seen.begin(), seen.end()};
}
}  // namespace
std::vector<ShaderKey> StageIndex::vs_stage_keys() const { return distinct_values({&vs_}); }
std::vector<ShaderKey> StageIndex::ps_stage_keys() const { return distinct_values({&ps_, &psf_}); }
std::vector<ShaderKey> StageIndex::vs_ids() const {
    std::vector<ShaderKey> out;
    out.reserve(vs_.size());
    for (const auto& [id, stage] : vs_) out.push_back(id);
    return out;
}
std::optional<std::string> StageIndex::stamp_of(std::string_view text) {
    const std::string head = "NWSI " + std::to_string(shcache::kFormatVersion) + " ";
    const auto eol = text.find('\n');
    if (eol == std::string_view::npos || text.substr(0, head.size()) != head) return std::nullopt;
    return std::string(text.substr(head.size(), eol - head.size()));
}

void StageIndex::set_psf(const ShaderKey& id, const ShaderKey& stage) { psf_[id] = stage; }
std::optional<ShaderKey> StageIndex::psf(const ShaderKey& id) const {
    const auto it = psf_.find(id);
    return it == psf_.end() ? std::nullopt : std::optional<ShaderKey>(it->second);
}

const PsVariant* match_ps(const PsCatalog& c, const ShaderKey& ps_id,
                          const ShaderKey& full_id, uint32_t cube) {
    const auto it = c.by_id.find(ps_id);
    if (it == c.by_id.end() || zero(full_id)) {
        return nullptr;
    }
    for (const auto& v : it->second) {
        if (shcache::ps_stage_full_id(v.program, v.regs, cube) == full_id) {
            return &v;
        }
    }
    return nullptr;
}

std::string StageIndex::serialize(std::string_view stamp) const {
    std::string out = "NWSI " + std::to_string(shcache::kFormatVersion) + " " +
                      std::string(stamp) + "\n";
    for (const auto& [id, key] : ps_) {
        out += "P " + id.hex() + " " + key.hex() + "\n";
    }
    for (const auto& [id, key] : vs_) {
        out += "V " + id.hex() + " " + key.hex() + "\n";
    }
    for (const auto& [id, key] : psf_) {
        out += "F " + id.hex() + " " + key.hex() + "\n";
    }
    return out;
}

bool StageIndex::parse(std::string_view text, std::string_view stamp) {
    ps_.clear();
    vs_.clear();
    psf_.clear();
    std::istringstream in{std::string(text)};
    std::string line;
    if (!std::getline(in, line) ||
        line != "NWSI " + std::to_string(shcache::kFormatVersion) + " " + std::string(stamp)) {
        return false;
    }
    std::map<ShaderKey, ShaderKey> ps, vs, psf;
    while (std::getline(in, line)) {
        if (line.size() != 2 + 32 + 1 + 32 || line[1] != ' ' || line[34] != ' ' ||
            (line[0] != 'P' && line[0] != 'V' && line[0] != 'F')) {
            return false;
        }
        ShaderKey id, key;
        if (!parse_hex_key(std::string_view(line).substr(2, 32), id) ||
            !parse_hex_key(std::string_view(line).substr(35, 32), key)) {
            return false;
        }
        (line[0] == 'P' ? ps : line[0] == 'V' ? vs : psf)[id] = key;
    }
    ps_ = std::move(ps);
    vs_ = std::move(vs);
    psf_ = std::move(psf);
    return true;
}

bool StageIndex::load(const std::filesystem::path& file, std::string_view stamp) {
    std::vector<uint8_t> bytes;
    if (!read_all(file, bytes)) {
        return false;
    }
    return parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()),
                 stamp);
}

bool StageIndex::save(const std::filesystem::path& file, std::string_view stamp) const {
    const auto text = serialize(stamp);
    return write_atomic(file, std::vector<uint8_t>(text.begin(), text.end()));
}

// -------------------------------------------------------------- signatures

std::vector<SigRecord> signatures_from_cache(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> blobs;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir / "src", ec), end; !ec && it != end;
         it.increment(ec)) {
        if (it->path().extension() == ".nwsrc") {
            blobs.push_back(it->path());
        }
    }
    std::sort(blobs.begin(), blobs.end());
    shcache::ShaderDiskCache disk(dir);
    struct Less {
        bool operator()(const std::pair<ShaderKey, std::vector<shcache::VertexSigEntry>>& a,
                        const std::pair<ShaderKey, std::vector<shcache::VertexSigEntry>>& b) const {
            if (!(a.first == b.first)) {
                return a.first < b.first;
            }
            return std::lexicographical_compare(
                a.second.begin(), a.second.end(), b.second.begin(), b.second.end(),
                [](const auto& x, const auto& y) {
                    return std::tie(x.semantic, x.components, x.dst_sel) <
                           std::tie(y.semantic, y.components, y.dst_sel);
                });
        }
    };
    std::map<std::pair<ShaderKey, std::vector<shcache::VertexSigEntry>>, SigRecord, Less> found;
    for (const auto& b : blobs) {
        ShaderKey key;
        if (!parse_hex_key(b.stem().string(), key)) {
            continue;
        }
        shcache::ShaderSource src;
        if (!disk.load_source(key, src)) {
            continue;
        }
        try {
            auto inputs = latte_vertex_inputs(src.fetch_program, src.vs_regs);
            const auto prog = shcache::program_id(src.vs_program);
            auto sig = shcache::vertex_signature(inputs);
            found.emplace(std::make_pair(prog, std::move(sig)), SigRecord{prog, std::move(inputs)});
        } catch (const std::exception&) {
        }
    }
    std::vector<SigRecord> out;
    for (auto& [k, v] : found) {
        out.push_back(std::move(v));
    }
    return out;
}

std::vector<uint8_t> serialize_signatures(const std::vector<SigRecord>& s) {
    std::vector<uint8_t> body;
    for (const auto& r : s) {
        put<uint64_t>(body, r.vs_program.lo);
        put<uint64_t>(body, r.vs_program.hi);
        put<uint32_t>(body, static_cast<uint32_t>(r.inputs.size()));
        for (const auto& i : r.inputs) {
            put<uint32_t>(body, i.semantic);
            put<uint32_t>(body, i.buffer);
            put<uint32_t>(body, i.offset);
            put<uint32_t>(body, i.data_format);
            put<uint32_t>(body, i.num_format);
            put<uint8_t>(body, i.is_signed ? 1 : 0);
            for (uint32_t d : i.dst_sel) {
                put<uint32_t>(body, d);
            }
            put<uint32_t>(body, i.endian);
        }
    }
    std::vector<uint8_t> out;
    put<uint32_t>(out, kSigMagic);
    put<uint32_t>(out, kSigVersion);
    put<uint32_t>(out, shcache::kFormatVersion);
    put<uint64_t>(out, s.size());
    put<uint64_t>(out, body.size());
    put<uint64_t>(out, shcache::fnv64(body.data(), body.size()));
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

std::string parse_signatures(std::span<const uint8_t> bytes, std::vector<SigRecord>& out) {
    Cursor c{bytes};
    if (c.get<uint32_t>() != kSigMagic || c.bad) {
        return "not a signature file";
    }
    const uint32_t ver = c.get<uint32_t>(), fmt = c.get<uint32_t>();
    const uint64_t count = c.get<uint64_t>(), size = c.get<uint64_t>(), sum = c.get<uint64_t>();
    if (c.bad) {
        return "truncated header";
    }
    if (ver != kSigVersion || fmt != shcache::kFormatVersion) {
        return "signature file version mismatch";
    }
    if (size != bytes.size() - c.pos) {
        return "truncated body";
    }
    const auto body = bytes.subspan(c.pos);
    if (shcache::fnv64(body.data(), body.size()) != sum) {
        return "checksum mismatch";
    }
    Cursor b{body};
    std::vector<SigRecord> recs;
    for (uint64_t k = 0; k < count; ++k) {
        SigRecord r;
        r.vs_program.lo = b.get<uint64_t>();
        r.vs_program.hi = b.get<uint64_t>();
        const uint32_t n = b.get<uint32_t>();
        if (b.bad || n > 64) {
            return "damaged record";
        }
        for (uint32_t i = 0; i < n; ++i) {
            LatteVertexInput in;
            in.semantic = b.get<uint32_t>();
            in.buffer = b.get<uint32_t>();
            in.offset = b.get<uint32_t>();
            in.data_format = b.get<uint32_t>();
            in.num_format = b.get<uint32_t>();
            in.is_signed = b.get<uint8_t>() != 0;
            for (auto& d : in.dst_sel) {
                d = b.get<uint32_t>();
            }
            in.endian = b.get<uint32_t>();
            r.inputs.push_back(in);
        }
        if (b.bad) {
            return "damaged record";
        }
        recs.push_back(std::move(r));
    }
    if (b.pos != body.size()) {
        return "trailing bytes";
    }
    out = std::move(recs);
    return {};
}

bool write_signatures(const std::filesystem::path& file, const std::vector<SigRecord>& s) {
    return write_atomic(file, serialize_signatures(s));
}

std::vector<SigRecord> canonical_signatures(std::vector<SigRecord> all) {
    using SigKey = std::vector<std::array<uint32_t, 6>>;
    const auto sig_key = [](const SigRecord& r) {
        SigKey k;
        for (const auto& v : shcache::vertex_signature(r.inputs))
            k.push_back({v.semantic, v.components, v.dst_sel[0], v.dst_sel[1], v.dst_sel[2], v.dst_sel[3]});
        return k;
    };
    struct Item {
        shcache::ShaderKey program;
        SigKey sig;
        std::vector<uint8_t> bytes;  // the whole record: a fixed pick among equal signatures
        size_t index;
    };
    std::vector<Item> items;
    items.reserve(all.size());
    for (size_t i = 0; i < all.size(); ++i)
        items.push_back({all[i].vs_program, sig_key(all[i]), serialize_signatures({all[i]}), i});
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        return std::tie(a.program.lo, a.program.hi, a.sig, a.bytes) < std::tie(b.program.lo, b.program.hi, b.sig, b.bytes);
    });
    std::vector<SigRecord> out;
    const Item* prev = nullptr;
    for (const auto& it : items) {
        if (prev != nullptr && prev->program == it.program && prev->sig == it.sig) continue;
        out.push_back(std::move(all[it.index]));
        prev = &it;
    }
    return out;
}

std::string read_signatures(const std::filesystem::path& file, std::vector<SigRecord>& out) {
    std::vector<uint8_t> bytes;
    if (!read_all(file, bytes)) {
        return "cannot read " + file.string();
    }
    return parse_signatures(bytes, out);
}

// ---------------------------------------------------------------- variants

namespace {
bool parse_key_hex(std::string_view s, shcache::ShaderKey& k) {
    if (s.size() != 32) return false;
    for (const char ch : s) {
        if (!std::isxdigit(static_cast<unsigned char>(ch))) return false;
    }
    const std::string t(s);
    k.hi = std::strtoull(t.substr(0, 16).c_str(), nullptr, 16);
    k.lo = std::strtoull(t.substr(16).c_str(), nullptr, 16);
    return true;
}
}  // namespace

std::string serialize_variants(std::vector<VariantRecord> records) {
    std::sort(records.begin(), records.end());
    records.erase(std::unique(records.begin(), records.end()), records.end());
    std::string out = "# nWiiU shader register variants: V <vs_id> <base program> <word>=<hex>,... (numbers only)\n";
    if (std::any_of(records.begin(), records.end(), [](const VariantRecord& r) { return r.pixel; })) {
        out += "# pixel variants: P <ps_full> <base ps_id> <cube hex> <word>=<hex>,...\n";
    }
    for (const auto& r : records) {
        char cube[16] = "";
        if (r.pixel) std::snprintf(cube, sizeof cube, " %x", r.cube);
        out += std::string(r.pixel ? "P " : "V ") + r.vs_id.hex() + " " + r.base_program.hex() + cube + " ";
        for (size_t i = 0; i < r.edits.size(); ++i) {
            char buf[32];
            std::snprintf(buf, sizeof buf, "%s%u=%x", i == 0 ? "" : ",", r.edits[i].first, r.edits[i].second);
            out += buf;
        }
        out += "\n";
    }
    return out;
}

std::string parse_variants(std::string_view text, std::vector<VariantRecord>& out) {
    std::vector<VariantRecord> recs;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        const std::string line(text.substr(pos, end - pos));
        pos = end + 1;
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ls(line);
        std::string tag, id, base, edits, cube;
        if (!(ls >> tag >> id >> base) || (tag != "V" && tag != "P")) return "malformed variant line";
        VariantRecord r;
        r.pixel = tag == "P";
        if (r.pixel) {
            char* ce = nullptr;
            if (!(ls >> cube) || cube.size() > 8 || !std::isxdigit(static_cast<unsigned char>(cube[0]))) {
                return "bad pixel variant cube mask";
            }
            r.cube = static_cast<uint32_t>(std::strtoul(cube.c_str(), &ce, 16));
            if (*ce != 0) return "bad pixel variant cube mask";
        }
        if (!(ls >> edits)) return "malformed variant line";
        if (!parse_key_hex(id, r.vs_id) || !parse_key_hex(base, r.base_program)) return "bad variant key";
        size_t p = 0;
        while (p < edits.size()) {
            size_t comma = edits.find(',', p);
            if (comma == std::string::npos) comma = edits.size();
            const std::string item = edits.substr(p, comma - p);
            const auto eq = item.find('=');
            if (eq == std::string::npos || eq == 0 || eq + 1 >= item.size()) return "bad variant edit";
            char* e1 = nullptr;
            char* e2 = nullptr;
            const unsigned long idx = std::strtoul(item.c_str(), &e1, 10);
            const unsigned long long val = std::strtoull(item.c_str() + eq + 1, &e2, 16);
            if (e1 != item.c_str() + eq || *e2 != 0 || idx > 0xFFFF || val > 0xFFFFFFFFull) return "bad variant edit";
            if (!r.edits.empty() && r.edits.back().first >= idx) return "variant edits not ascending";
            r.edits.emplace_back(static_cast<uint32_t>(idx), static_cast<uint32_t>(val));
            p = comma + 1;
        }
        if (r.edits.empty()) return "variant without edits";
        if (r.edits.size() > kMaxVariantEdits) return "variant with more than 64 edits";
        recs.push_back(std::move(r));
    }
    out = std::move(recs);
    return {};
}

std::string read_variants(const std::filesystem::path& file, std::vector<VariantRecord>& out) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return "cannot read " + file.string();
    std::ostringstream ss;
    ss << in.rdbuf();
    return parse_variants(ss.str(), out);
}

bool write_variants(const std::filesystem::path& file, const std::vector<VariantRecord>& records) {
    const std::string text = serialize_variants(records);
    // never write a file the reader refuses (one bad record would make every player's scan drop them all)
    std::vector<VariantRecord> check;
    if (!parse_variants(text, check).empty()) return false;
    return write_atomic(file, std::vector<uint8_t>(text.begin(), text.end()));
}

std::optional<std::vector<std::pair<uint32_t, uint32_t>>> diff_words(std::span<const uint32_t> base,
                                                                      std::span<const uint32_t> target,
                                                                      size_t max_words) {
    if (base.size() != target.size()) return std::nullopt;
    std::vector<std::pair<uint32_t, uint32_t>> edits;
    for (size_t i = 0; i < base.size(); ++i) {
        if (base[i] == target[i]) continue;
        if (edits.size() >= max_words) return std::nullopt;
        edits.emplace_back(static_cast<uint32_t>(i), target[i]);
    }
    return edits;
}

// ---------------------------------------------------------------- coverage

std::vector<LiveLine> parse_live_lines(std::string_view log) {
    std::vector<LiveLine> out;
    size_t pos = 0;
    while (pos < log.size()) {
        size_t end = log.find('\n', pos);
        if (end == std::string_view::npos) {
            end = log.size();
        }
        const std::string line(log.substr(pos, end - pos));
        pos = end + 1;
        const auto at = line.find("SHADER-LIVE ");
        if (at == std::string::npos) {
            continue;
        }
        const char* p = line.c_str() + at + 12;
        LiveLine l;
        if (std::strncmp(p, "pipeline ", 9) == 0) {
            unsigned hi = 0, lo = 0, blend = 0;
            if (std::sscanf(p + 9, "%8x%8x blend=%x", &hi, &lo, &blend) != 3) {
                continue;
            }
            l.pipeline = true;
            l.pipeline_hash = (static_cast<uint64_t>(hi) << 32) | lo;
            l.blend = blend;
            unsigned long long fmt = 0, raster = 0;
            if (const char* f = std::strstr(p, " fmt=");
                f != nullptr && std::sscanf(f, " fmt=%llx raster=%llx", &fmt, &raster) == 2) {
                l.has_full = true;
                l.format_pack = fmt;
                l.raster_key = raster;
            }
            out.push_back(l);
        } else if (std::strncmp(p, "translate ", 10) == 0) {
            char hex[40] = {};
            if (std::sscanf(p + 10, "%32s", hex) != 1 || !parse_hex_key(hex, l.key)) {
                continue;
            }
            out.push_back(l);
        }
    }
    return out;
}

Coverage coverage(const std::vector<LiveLine>& lines, const std::vector<PipelineRecord>& list) {
    std::set<std::pair<uint64_t, uint32_t>> base;
    std::set<std::tuple<uint64_t, uint32_t, uint64_t, uint64_t>> full;
    std::set<ShaderKey> keys;
    for (const auto& r : list) {
        base.insert({r.pipeline_hash, r.blend_word});
        full.insert({r.pipeline_hash, r.blend_word, r.format_pack, r.raster_key});
        keys.insert(r.key);
    }
    Coverage c;
    for (const auto& l : lines) {
        if (l.pipeline) {
            ++c.pipelines;
            const bool b = base.count({l.pipeline_hash, l.blend}) != 0;
            c.pipelines_covered += b ? 1 : 0;
            if (l.has_full) {
                ++c.pipelines_exact;
                c.pipelines_exact_covered +=
                    full.count({l.pipeline_hash, l.blend, l.format_pack, l.raster_key}) != 0 ? 1 : 0;
            }
        } else {
            ++c.translates;
            c.translates_covered += keys.count(l.key) != 0 ? 1 : 0;
        }
    }
    return c;
}

VariantCheck check_variants(std::vector<PipelineRecord>& records, std::vector<VariantRecord>& variants,
                            const std::vector<ShaderKey>& index_vs, bool drop_unresolved,
                            const PsCatalog* catalog) {
    VariantCheck c;
    c.variants_in = variants.size();
    c.records_in = records.size();
    const std::set<ShaderKey> indexed(index_vs.begin(), index_vs.end());
    std::map<ShaderKey, const VariantRecord*> dropped;  // vs_id -> variant not rebuilt
    std::map<ShaderKey, const VariantRecord*> dropped_ps;  // ps_full -> pixel variant the catalog cannot match
    for (const auto& v : variants) {
        if (v.pixel) {
            if (catalog != nullptr && match_ps(*catalog, v.base_program, v.vs_id, v.cube) == nullptr) {
                dropped_ps.emplace(v.vs_id, &v);
            }
        } else if (indexed.count(v.vs_id) == 0) {
            dropped.emplace(v.vs_id, &v);
        }
    }
    std::map<ShaderKey, size_t> per_variant, per_unresolved, per_variant_ps;
    struct PsMiss { ShaderKey ps_id; uint32_t cube = 0; size_t records = 0; };
    std::map<ShaderKey, PsMiss> per_ps;  // ps_full -> miss
    std::vector<PipelineRecord> kept;
    kept.reserve(records.size());
    for (auto& r : records) {
        const bool checked = !(r.vs_id == ShaderKey{}) && !(r.ps_id == ShaderKey{});
        c.records_checked += checked ? 1 : 0;
        if (!checked) {
            kept.push_back(std::move(r));
            continue;
        }
        if (indexed.count(r.vs_id) != 0) {
            if (!zero(r.ps_full) && dropped_ps.count(r.ps_full) != 0) {
                ++per_variant_ps[r.ps_full];
                ++c.records_dropped_variant;
                continue;
            }
            if (catalog != nullptr && !zero(r.ps_full) && match_ps(*catalog, r.ps_id, r.ps_full, r.ps_cube) == nullptr) {
                auto& m = per_ps[r.ps_full];
                m.ps_id = r.ps_id;
                m.cube = r.ps_cube;
                ++m.records;
                ++c.records_unresolved_ps;
                if (drop_unresolved) {
                    ++c.records_dropped_unresolved;
                    continue;
                }
            }
            kept.push_back(std::move(r));
            continue;
        }
        if (dropped.count(r.vs_id) != 0) {
            ++per_variant[r.vs_id];
            ++c.records_dropped_variant;
            continue;
        }
        ++per_unresolved[r.vs_id];
        ++c.records_unresolved;
        if (drop_unresolved) {
            ++c.records_dropped_unresolved;
            continue;
        }
        kept.push_back(std::move(r));
    }
    for (const auto& [id, v] : dropped) {
        const auto n = per_variant.count(id) != 0 ? per_variant[id] : 0;
        c.lines.push_back("drop variant " + id.hex() + " base " + v->base_program.hex() +
                          ": not in the scan's stage index (not rebuilt from the dump or not translated), " +
                          std::to_string(n) + " dependent list records dropped");
    }
    for (const auto& [id, v] : dropped_ps) {
        const auto n = per_variant_ps.count(id) != 0 ? per_variant_ps[id] : 0;
        c.lines.push_back("drop pixel variant " + id.hex() + " base " + v->base_program.hex() +
                          ": not rebuilt into the scan's PS catalog (base program not in the dump or id mismatch), " +
                          std::to_string(n) + " dependent list records dropped");
    }
    for (const auto& [id, n] : per_unresolved) {
        c.lines.push_back(std::string(drop_unresolved ? "drop" : "keep") + " unresolved vs " + id.hex() +
                          ": no scanned stage and no variant gives it, " + std::to_string(n) + " list records" +
                          (drop_unresolved ? " dropped" : " (the prepare gate counts them)"));
    }
    for (const auto& [full, m] : per_ps) {
        const auto it = catalog->by_id.find(m.ps_id);
        char cube[16];
        std::snprintf(cube, sizeof cube, "%x", m.cube);
        const std::string why = it == catalog->by_id.end()
                                    ? "PS program not in the scanned dump"
                                    : "none of the program's " + std::to_string(it->second.size()) +
                                          " scanned register sets gives it (PS register variant)";
        c.lines.push_back(std::string(drop_unresolved ? "drop" : "keep") + " unresolved ps " + m.ps_id.hex() +
                          " full " + full.hex() + " cube " + cube + ": " + why + ", " + std::to_string(m.records) +
                          " list records" + (drop_unresolved ? " dropped" : " (the prepare gate counts them)"));
    }
    c.variants_dropped = dropped.size() + dropped_ps.size();
    if (c.variants_dropped != 0) {
        std::vector<VariantRecord> keep_vars;
        for (auto& v : variants)
            if ((v.pixel ? dropped_ps.count(v.vs_id) : dropped.count(v.vs_id)) == 0) keep_vars.push_back(std::move(v));
        variants = std::move(keep_vars);
    }
    records = std::move(kept);
    return c;
}

}  // namespace nwii::runtime::plist
