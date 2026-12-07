#include "runtime/shader_scan.h"
#include "runtime/pipeline_list.h"

#include "runtime/gfd.h"
#include "runtime/lz.h"
#include "runtime/nw4f_bfsha.h"
#include "runtime/latte_shader.h"
#include "runtime/msl_convert.h"
#include "runtime/pm4_shader.h"

#include <algorithm>
#include <functional>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

#include <unistd.h>

namespace nwii::runtime::scan {

namespace {

// ------------------------------------------------------------------ helpers

std::string trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

bool read_file(const std::filesystem::path& p, std::vector<uint8_t>& out) {
    std::ifstream in(p, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const auto size = in.tellg();
    if (size < 0) return false;
    out.resize(static_cast<size_t>(size));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(out.data()), size);
    return static_cast<bool>(in);
}

bool write_text_atomic(const std::filesystem::path& p, const std::string& text) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    auto tmp = p;
    tmp += ".tmp" + std::to_string(::getpid());
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << text;
        if (!out) return false;
    }
    std::filesystem::rename(tmp, p, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

shcache::ShaderKey bytes_key(std::span<const uint8_t> bytes) {
    return {shcache::fnv64(bytes.data(), bytes.size()),
            shcache::fnv64(bytes.data(), bytes.size(), 0x84222325CBF29CE4ull)};
}

std::string first_line(const char* what) {
    std::string s = what != nullptr ? what : "";
    const auto nl = s.find('\n');
    return nl == std::string::npos ? s : s.substr(0, nl);
}

template <typename Fn>
void parallel_for(size_t count, unsigned threads, Fn&& fn) {
    std::atomic<size_t> next{0};
    const auto worker = [&] {
        for (;;) {
            const size_t i = next.fetch_add(1);
            if (i >= count) return;
            fn(i);
        }
    };
    const unsigned n = std::max(1u, std::min<unsigned>(threads, 64));
    std::vector<std::thread> pool;
    for (unsigned i = 1; i < n; ++i) pool.emplace_back(worker);
    worker();
    for (auto& t : pool) t.join();
}

bool contains(const std::vector<std::string>& v, std::string_view s) {
    return std::find(v.begin(), v.end(), s) != v.end();
}

// --------------------------------------------------------------- scan state

struct UniqueStage {
    pm4::ShaderObject obj;
    std::vector<uint8_t> program;
    std::string archive;     // first archive (sorted) containing it
    uint32_t index = 0;      // stage index there
    uint32_t sources = 0;
    bool streamout_only = true;  // every archive using it is vertex-only
};

struct StageId {  // dedupe key
    std::vector<uint32_t> words;  // object words with the address word cleared
    std::vector<uint8_t> program;
    bool operator<(const StageId& o) const {
        return std::tie(words, program) < std::tie(o.words, o.program);
    }
};

struct SigLess {
    bool operator()(const std::vector<shcache::VertexSigEntry>& a,
                    const std::vector<shcache::VertexSigEntry>& b) const {
        return std::lexicographical_compare(
            a.begin(), a.end(), b.begin(), b.end(), [](const auto& x, const auto& y) {
                return std::tie(x.semantic, x.components, x.dst_sel) <
                       std::tie(y.semantic, y.components, y.dst_sel);
            });
    }
};

}  // namespace

// ------------------------------------------------------------------ profile

ProfileResult parse_profile(std::string_view text) {
    ProfileResult result;
    Profile p;
    bool in_section = false, found = false;
    std::istringstream in{std::string(text)};
    std::string line;
    const auto parse_string = [](std::string_view v, std::string& out) {
        v = std::string_view(v);
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') {
            out = std::string(v.substr(1, v.size() - 2));
            return true;
        }
        return false;
    };
    while (std::getline(in, line)) {
        if (const auto first = line.find_first_not_of(" \t"); first != std::string::npos && line[first] == '#') continue;
        const auto hash = line.find('#');
        // '#' inside quotes is not used by this section; strip comments simply
        if (hash != std::string::npos && line.find('"') == std::string::npos) {
            line.erase(hash);
        } else if (hash != std::string::npos) {
            // comment after the last quote
            const auto lastq = line.rfind('"');
            if (hash > lastq) line.erase(hash);
        }
        const std::string t = trim(line);
        if (t.empty()) continue;
        if (t.front() == '[') {
            in_section = t == "[shader_scan]";
            found |= in_section;
            continue;
        }
        if (!in_section) continue;
        const auto eq = t.find('=');
        if (eq == std::string::npos) {
            result.error = "malformed line in [shader_scan]: " + t;
            return result;
        }
        const std::string key = trim(t.substr(0, eq));
        const std::string val = trim(t.substr(eq + 1));
        const auto parse_array = [&](std::vector<std::string>& out) {
            if (val.size() < 2 || val.front() != '[' || val.back() != ']') return false;
            out.clear();
            std::string inner = val.substr(1, val.size() - 2);
            size_t pos = 0;
            while (pos < inner.size()) {
                const auto a = inner.find('"', pos);
                if (a == std::string::npos) break;
                const auto b = inner.find('"', a + 1);
                if (b == std::string::npos) return false;
                out.push_back(inner.substr(a + 1, b - a - 1));
                pos = b + 1;
            }
            return true;
        };
        bool ok = true;
        if (key == "containers") ok = parse_array(p.containers);
        else if (key == "roots") ok = parse_array(p.roots);
        else if (key == "compression") ok = parse_array(p.compression);
        else if (key == "extensions") ok = parse_array(p.extensions);
        else if (key == "key_path") ok = parse_string(val, p.key_path);
        else if (key == "skip_streamout") {
            ok = val == "true" || val == "false";
            p.skip_streamout = val == "true";
        } else if (key == "max_vs_signatures_per_program") {
            char* end = nullptr;
            const unsigned long n = std::strtoul(val.c_str(), &end, 10);
            ok = end != val.c_str() && *end == 0 && n <= 4096;
            p.max_vs_signatures_per_program = static_cast<uint32_t>(n);
        } else {
            result.error = "unknown [shader_scan] key: " + key;
            return result;
        }
        if (!ok) {
            result.error = "bad value for [shader_scan] " + key + ": " + val;
            return result;
        }
    }
    if (!found) {
        result.error = "profile has no [shader_scan] section";
        return result;
    }
    result.profile = std::move(p);
    return result;
}

ProfileResult load_profile(const std::filesystem::path& file) {
    std::ifstream in(file);
    if (!in) {
        ProfileResult r;
        r.error = "cannot read profile " + file.string();
        return r;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return parse_profile(ss.str());
}

std::string validate_profile(const Profile& p) {
    for (const auto& c : p.containers) {
        if (c != "nw4f_bfsha" && c != "gfd" && c != "rpx_gfd") {
            return "unknown container kind '" + c + "'";
        }
    }
    for (const auto& c : p.compression) {
        if (c != "lz11_wrapped" && c != "gzip" && c != "none") {
            return "unknown compression '" + c + "'";
        }
    }
    if (p.key_path != "pm4_dl" && p.key_path != "gx2_struct") {
        return "unknown key_path '" + p.key_path + "'";
    }
    if (p.key_path == "gx2_struct" && contains(p.containers, "nw4f_bfsha")) {
        return "key_path gx2_struct does not match container nw4f_bfsha (display-list titles use pm4_dl)";
    }
    if (p.containers.empty()) {
        return "[shader_scan] containers is empty (nothing to scan)";
    }
    return {};
}

std::vector<std::string> debug_env_set() {
    std::vector<std::string> set;
    for (const char* n : {"NWIIU_GPU_DEBUG_SOLID", "NWIIU_GPU_DEBUG_VERTEX",
                          "NWIIU_GPU_DEBUG_FRAGMENT", "NWIIU_GPU_DEBUG_SAMPLE"}) {
        if (std::getenv(n) != nullptr) set.push_back(n);
    }
    return set;
}

// ------------------------------------------------------------ report/manifest

std::string normalise_failure(std::string_view message) {
    std::string line(message.substr(0, message.find('\n')));
    std::string out;
    for (size_t i = 0; i < line.size();) {
        const unsigned char c = static_cast<unsigned char>(line[i]);
        const bool prev_word = i > 0 && (std::isalnum(static_cast<unsigned char>(line[i - 1])) ||
                                         line[i - 1] == '_');
        if (std::isdigit(c) && !prev_word) {
            while (i < line.size() && std::isalnum(static_cast<unsigned char>(line[i]))) ++i;
            out += '#';
        } else {
            out += line[i++];
        }
    }
    if (out.size() > 100) out.resize(100);
    return out;
}

// Debug aid: NWIIU_SCAN_DUMP_FAILED=dir writes the raw program bytes of each failing stage.
void dump_failed_program(const std::string& name, const std::vector<uint8_t>& program) {
    const char* dir = std::getenv("NWIIU_SCAN_DUMP_FAILED");
    if (dir == nullptr || *dir == 0) return;
    std::ofstream f(std::string(dir) + "/" + name + ".bin", std::ios::binary);
    f.write(reinterpret_cast<const char*>(program.data()), static_cast<std::streamsize>(program.size()));
}

// Debug aid (tphd-gx2): NWIIU_SCAN_MSL_DIR=dir converts every stage this scan translates (PS stages,
// VS conformance translations) to MSL with the Metal backend's converter (msl::spirv_to_msl) and writes
// <dir>/<name>.metal for an offline `xcrun metal` check. A conversion failure is reported as a stage
// failure ("msl: ..."). Off (unset) = no conversion, no files, report unchanged.
static const char* scan_msl_dir() {
    const char* dir = std::getenv("NWIIU_SCAN_MSL_DIR");
    return dir != nullptr && *dir != 0 ? dir : nullptr;
}
// Returns the conversion error ("" = converted and written, or the aid is off).
static std::string scan_msl_write(const LatteStage& st, bool vertex, const std::string& name) {
    const char* dir = scan_msl_dir();
    if (dir == nullptr) return {};
    try {
        const auto text = msl::spirv_to_msl(st.spirv, vertex ? msl::Stage::vertex : msl::Stage::fragment,
                                            static_cast<uint32_t>(st.sampler_slots.size()));
        std::ofstream f(std::string(dir) + "/" + name + ".metal", std::ios::binary);
        f << text;
    } catch (const std::exception& e) {
        return std::string("msl: ") + e.what();
    }
    return {};
}

std::string Report::text() const {
    std::ostringstream o;
    o << "files=" << files_seen << " archives=" << archives << " archive_errors="
      << archives_failed << " duplicate_archives=" << archives_duplicate << "\n";
    if (gfd_files != 0 || gfd_shaders != 0) {
        o << "gfd files=" << gfd_files << " shaders=" << gfd_shaders << "\n";
    }
    o << "stages vs=" << vs_stages << " ps=" << ps_stages << " other=" << other_stages
      << " unique_vs=" << unique_vs << " unique_ps=" << unique_ps
      << " programs=" << programs << "\n";
    o << "streamout archives=" << streamout_archives << " skipped_vs=" << streamout_skipped << "\n";
    o << "ps translated=" << ps_translated << " cached=" << ps_cached << "\n";
    o << "vs translated=" << vs_translated << " cached=" << vs_cached
      << " conformance_only=" << vs_conformance << " no_signature=" << vs_no_signature << "\n";
    o << "pairs written=" << pair_written << " cached=" << pair_cached << "\n";
    o << "blobs harvested=" << blobs_harvested << " failed=" << blobs_failed << "\n";
    o << "signatures file records=" << sig_records << " matched=" << sig_matched
      << " stage_index_entries=" << index_entries << "\n";
    if (variants_loaded != 0 || variants_emitted != 0) {
        o << "variants loaded=" << variants_loaded << " built=" << variants_built << " emitted=" << variants_emitted << "\n";
        for (const auto& m : variant_misses) o << "  variant miss " << m << "\n";
    }
    if (verify_blobs != 0) {
        o << "verify blobs=" << verify_blobs << " pair_hit=" << verify_pair_hit
          << " vs_stage_hit=" << verify_vs_hit << " ps_stage_hit=" << verify_ps_hit << "\n";
        for (const auto& m : verify_misses) o << "  verify miss " << m << "\n";
    }
    o << "failures=" << failures.size() << "\n";
    for (const auto& [group, count] : failure_groups) {
        o << "  " << count << " x " << group << "\n";
        const auto s = failure_sample.find(group);
        if (s != failure_sample.end()) o << "      e.g. " << s->second << "\n";
    }
    for (const auto& f : failures) o << "  fail " << f.where << ": " << first_line(f.message.c_str()) << "\n";
    for (const auto& e : archive_errors) o << "archive error: " << e << "\n";
    return o.str();
}

std::string write_manifest(const std::vector<ManifestEntry>& entries) {
    std::string out = "NWSM1\n";
    for (const auto& e : entries) {
        out += e.kind + "\t" + e.archive + "\t" + std::to_string(e.index) + "\t" + e.key +
               "\t" + e.status + "\t" + std::to_string(e.sources) + "\n";
    }
    return out;
}

std::optional<std::vector<ManifestEntry>> parse_manifest(std::string_view text) {
    std::istringstream in{std::string(text)};
    std::string line;
    if (!std::getline(in, line) || line != "NWSM1") return std::nullopt;
    std::vector<ManifestEntry> out;
    while (std::getline(in, line)) {
        std::vector<std::string> f;
        size_t pos = 0;
        for (;;) {
            const auto tab = line.find('\t', pos);
            if (tab == std::string::npos) {
                f.push_back(line.substr(pos));
                break;
            }
            f.push_back(line.substr(pos, tab - pos));
            pos = tab + 1;
        }
        if (f.size() != 6) return std::nullopt;
        ManifestEntry e;
        e.kind = f[0];
        e.archive = f[1];
        char* end = nullptr;
        e.index = static_cast<uint32_t>(std::strtoul(f[2].c_str(), &end, 10));
        if (end == f[2].c_str() || *end != 0) return std::nullopt;
        e.key = f[3];
        e.status = f[4];
        e.sources = static_cast<uint32_t>(std::strtoul(f[5].c_str(), &end, 10));
        if (end == f[5].c_str() || *end != 0) return std::nullopt;
        out.push_back(std::move(e));
    }
    return out;
}

// ----------------------------------------------------------------- the scan

Report run_scan(const Options& opt, std::vector<ManifestEntry>* manifest_out) {
    Report rep;
    if (const auto bad = debug_env_set(); !bad.empty()) {
        rep.refused = true;
        rep.refusal = "refusing to scan with " + bad.front() +
                      " set (keys would not match a normal run)";
        return rep;
    }
    if (const auto problem = validate_profile(opt.profile); !problem.empty()) {
        rep.refused = true;
        rep.refusal = problem;
        return rep;
    }
    const std::string stamp = opt.stamp.empty() ? shcache::build_stamp() : opt.stamp;
    const bool allow_lz = opt.profile.compression.empty() ||
                          contains(opt.profile.compression, "lz11_wrapped");
    const bool allow_raw = opt.profile.compression.empty() ||
                           contains(opt.profile.compression, "none");
    // gzip-wrapped gfd files (`*.pack.gz` resource packs): only when named, so profiles
    // written before this kind keep their file set.
    const bool allow_gz = contains(opt.profile.compression, "gzip");

    // ---- container walk (sorted)
    std::vector<std::filesystem::path> files, gfd_files;
    const bool want_gfd = contains(opt.profile.containers, "gfd");
    const bool want_bfsha = contains(opt.profile.containers, "nw4f_bfsha");
    const bool want_rpx = contains(opt.profile.containers, "rpx_gfd");
    const std::vector<std::string> gfd_exts =
        opt.profile.extensions.empty() ? std::vector<std::string>{"gsh", "ptcl"} : opt.profile.extensions;
    for (const auto& root : opt.profile.roots) {
        std::error_code ec;
        const auto dir = opt.title_root / root;
        if (!std::filesystem::is_directory(dir, ec)) continue;
        for (std::filesystem::recursive_directory_iterator it(dir, ec), end; !ec && it != end;
             it.increment(ec)) {
            if (!it->is_regular_file(ec)) continue;
            const std::string name = it->path().filename().string();
            const bool lz = name.size() > 9 && name.compare(name.size() - 9, 9, ".bfsha.lz") == 0;
            const bool raw = name.size() > 6 && name.compare(name.size() - 6, 6, ".bfsha") == 0;
            if (want_bfsha && ((lz && allow_lz) || (raw && allow_raw))) files.push_back(it->path());
            if (want_gfd) {
                std::string base = name;
                bool wrapped = false, gz = false;
                if (base.size() > 3 && base.compare(base.size() - 3, 3, ".lz") == 0) {
                    base.resize(base.size() - 3);
                    wrapped = true;
                } else if (base.size() > 3 && base.compare(base.size() - 3, 3, ".gz") == 0) {
                    base.resize(base.size() - 3);
                    gz = true;
                }
                const auto dot = base.rfind('.');
                if (dot == std::string::npos) continue;
                if (gz ? !allow_gz : wrapped ? !allow_lz : !allow_raw) continue;
                if (contains(gfd_exts, base.substr(dot + 1))) gfd_files.push_back(it->path());
            }
        }
    }
    std::sort(gfd_files.begin(), gfd_files.end());
    // rpx_gfd: static GX2 shader structs in the title's own executables (<title_root>/code/*.rpx)
    std::set<std::filesystem::path> rpx_set;
    if (want_rpx) {
        std::error_code ec;
        for (std::filesystem::directory_iterator it(opt.title_root / "code", ec), end; !ec && it != end;
             it.increment(ec)) {
            if (it->is_regular_file(ec) && it->path().extension() == ".rpx") {
                rpx_set.insert(it->path());
                gfd_files.push_back(it->path());
            }
        }
    }
    if (opt.test_reverse_listing) std::reverse(files.begin(), files.end());
    std::sort(files.begin(), files.end());
    rep.files_seen = files.size();
    const auto progress_add = [&](uint64_t done, uint64_t total) {
        if (opt.progress_total != nullptr && total != 0) opt.progress_total->fetch_add(total);
        if (opt.progress_done != nullptr && done != 0) opt.progress_done->fetch_add(done);
    };
    progress_add(0, files.size() + gfd_files.size());

    // ---- parse archives (dedupe by content)
    struct ArchiveInfo {
        std::string name;  // file stem
        nw4f::Archive archive;
        uint32_t sources = 1;
    };
    std::vector<ArchiveInfo> archives;
    std::map<shcache::ShaderKey, size_t> seen;
    for (const auto& f : files) {
        progress_add(1, 0);
        std::vector<uint8_t> bytes;
        std::string stem = f.filename().string();
        for (const char* suffix : {".lz", ".bfsha"}) {
            const std::string s = suffix;
            if (stem.size() > s.size() && stem.compare(stem.size() - s.size(), s.size(), s) == 0) {
                stem.resize(stem.size() - s.size());
            }
        }
        if (!read_file(f, bytes)) {
            ++rep.archives_failed;
            rep.archive_errors.push_back(stem + ": cannot read file");
            continue;
        }
        if (f.extension() == ".lz") {
            auto d = lz::decompress_wrapped(bytes);
            if (!d) {
                ++rep.archives_failed;
                rep.archive_errors.push_back(stem + ": LZ decompression failed");
                continue;
            }
            bytes = std::move(*d);
        }
        const auto key = bytes_key(bytes);
        if (const auto it = seen.find(key); it != seen.end()) {
            ++archives[it->second].sources;
            ++rep.archives_duplicate;
            continue;
        }
        auto parsed = nw4f::parse_bfsha(bytes);
        if (!parsed.archive) {
            ++rep.archives_failed;
            rep.archive_errors.push_back(stem + ": " + parsed.error);
            continue;
        }
        seen[key] = archives.size();
        archives.push_back({stem, std::move(*parsed.archive), 1});
    }
    rep.archives = archives.size();

    // ---- synthesise runtime words for every stage, dedupe
    std::vector<UniqueStage> vs_list, ps_list;
    std::map<StageId, size_t> vs_index, ps_index;
    std::set<std::pair<size_t, size_t>> pair_set;     // unique (vs, ps)
    std::set<std::pair<size_t, size_t>> counted;      // (archive, unique) uses
    const auto note_failure = [&](const std::string& where, const std::string& message) {
        rep.failures.push_back({where, message});
        const auto g = normalise_failure(message);
        ++rep.failure_groups[g];
        rep.failure_sample.emplace(g, message);
    };
    for (size_t ai = 0; ai < archives.size(); ++ai) {
        const auto& a = archives[ai].archive;
        const bool streamout = a.vertex_only();
        rep.streamout_archives += streamout ? 1 : 0;
        std::vector<int64_t> stage_to_unique(a.stages.size(), -1);
        for (size_t si = 0; si < a.stages.size(); ++si) {
            const auto& st = a.stages[si];
            const std::string where = archives[ai].name + ":" +
                                      (st.kind == nw4f::StageKind::vertex ? "VS" : "PS") + "#" +
                                      std::to_string(si);
            if (st.kind == nw4f::StageKind::other) {
                ++rep.other_stages;
                continue;
            }
            const bool vertex = st.kind == nw4f::StageKind::vertex;
            (vertex ? rep.vs_stages : rep.ps_stages) += archives[ai].sources;
            const auto decoded = pm4::decode_list(st.dl_words);
            auto obj = vertex ? pm4::synth_vertex(decoded) : pm4::synth_pixel(decoded);
            if (!obj) {
                note_failure(where, "stage display list has no program registers");
                continue;
            }
            const uint32_t size = std::min(obj->program_size(), pm4::kMaxProgramBytes);
            if (size == 0 || size > st.program.size() + st.tail.size()) {
                note_failure(where, "program size mismatch (registers " + std::to_string(size) +
                                        ", record " + std::to_string(st.program.size()) + ")");
                continue;
            }
            // The display list's SQ_PGM_SIZE and the record's own program size can disagree (Color Splash: 9 vertex
            // stages list 3696 bytes, the record 2496); the game submits either one depending on the shader. Both
            // variants are emitted; the first (display list size) keeps the pair/stage bookkeeping, the second is a
            // pure addition for exact resolution.
            const auto emit = [&](pm4::ShaderObject variant_obj, uint32_t variant_size, bool primary) {
                std::vector<uint8_t> program(st.program);
                program.insert(program.end(), st.tail.begin(), st.tail.end());
                program.resize(variant_size);
                // same extension the runtime applies (SQ_PGM_SIZE can omit trailing fetch clauses)
                const uint32_t extent = static_cast<uint32_t>(
                    std::min<size_t>(latte_program_extent(program), pm4::kMaxProgramBytes));
                if (extent > variant_size && extent <= st.program.size() + st.tail.size()) {
                    program.assign(st.program.begin(), st.program.end());
                    program.insert(program.end(), st.tail.begin(), st.tail.end());
                    program.resize(extent);
                    variant_obj.words[variant_obj.size_word] = extent;
                }
                StageId id{variant_obj.words, program};
                id.words[variant_obj.ptr_word] = 0;
                auto& index = vertex ? vs_index : ps_index;
                auto& list = vertex ? vs_list : ps_list;
                auto [it, inserted] = index.emplace(std::move(id), list.size());
                if (inserted) {
                    UniqueStage u;
                    u.obj = std::move(variant_obj);
                    u.program = std::move(program);
                    u.archive = archives[ai].name;
                    u.index = static_cast<uint32_t>(si);
                    list.push_back(std::move(u));
                }
                auto& u = list[it->second];
                if (counted.insert({ai * 2 + (vertex ? 0 : 1), it->second}).second) {
                    u.sources += archives[ai].sources;
                    u.streamout_only = u.streamout_only && streamout;
                }
                if (primary) stage_to_unique[si] = static_cast<int64_t>(it->second);
            };
            emit(*obj, size, true);
            const uint32_t record_size = static_cast<uint32_t>(st.program.size());
            if (record_size != size && record_size >= 8 && record_size <= pm4::kMaxProgramBytes) {
                pm4::ShaderObject by_record = *obj;
                by_record.words[by_record.size_word] = record_size;
                emit(std::move(by_record), record_size, false);
            }
        }
        for (const auto& p : a.programs) {
            ++rep.programs;
            const int64_t v = stage_to_unique[p.vertex];
            const int64_t s = p.pixel >= 0 ? stage_to_unique[static_cast<size_t>(p.pixel)] : -1;
            if (v >= 0 && s >= 0) pair_set.insert({static_cast<size_t>(v), static_cast<size_t>(s)});
        }
    }

    // ---- gfd container: shaders embedded in other files (key words = the GX2 struct)
    if (!gfd_files.empty()) {
        struct GfdFile { std::string name; std::vector<gfd::Shader> shaders; bool failed = false; shcache::ShaderKey key; };
        std::vector<GfdFile> found(gfd_files.size());
        parallel_for(gfd_files.size(), opt.threads, [&](size_t i) {
            const auto& f = gfd_files[i];
            auto& g = found[i];
            g.name = f.filename().string();
            std::vector<uint8_t> bytes;
            if (!read_file(f, bytes)) { g.failed = true; return; }
            if (rpx_set.count(f) != 0) {
                g.key = bytes_key(bytes);
                const auto regions = gfd::rpx_data_regions(bytes);
                if (regions.empty()) { g.failed = true; return; }
                g.shaders = gfd::find_struct_shaders(regions);
                return;
            }
            if (f.extension() == ".lz") {
                auto d = lz::decompress_wrapped(bytes);
                if (!d) { g.failed = true; return; }
                bytes = std::move(*d);
            } else if (f.extension() == ".gz") {
                auto d = lz::gzip_decompress(bytes);
                if (!d) { g.failed = true; return; }
                bytes = std::move(*d);
            }
            g.key = bytes_key(bytes);
            g.shaders = gfd::find_shaders(bytes);
        });
        std::set<shcache::ShaderKey> gfd_seen;
        for (auto& g : found) {
            progress_add(1, 0);
            if (g.failed) {
                ++rep.archives_failed;
                rep.archive_errors.push_back(g.name + ": cannot read or decompress");
                continue;
            }
            if (!gfd_seen.insert(g.key).second) { ++rep.archives_duplicate; continue; }
            if (g.shaders.empty()) continue;
            ++rep.gfd_files;
            std::string stem = g.name;
            for (const char* suffix : {".lz", ".gz"}) {
                const std::string sfx = suffix;
                if (stem.size() > sfx.size() && stem.compare(stem.size() - sfx.size(), sfx.size(), sfx) == 0)
                    stem.resize(stem.size() - sfx.size());
            }
            for (size_t si = 0; si < g.shaders.size(); ++si) {
                auto& sh = g.shaders[si];
                ++rep.gfd_shaders;
                (sh.pixel ? rep.ps_stages : rep.vs_stages) += 1;
                pm4::ShaderObject obj;
                obj.words = sh.words;
                obj.size_word = sh.size_word;
                obj.ptr_word = sh.ptr_word;
                StageId id{obj.words, sh.program};
                auto& index = sh.pixel ? ps_index : vs_index;
                auto& list = sh.pixel ? ps_list : vs_list;
                auto [it, inserted] = index.emplace(std::move(id), list.size());
                if (inserted) {
                    UniqueStage u;
                    u.obj = std::move(obj);
                    u.program = std::move(sh.program);
                    u.archive = stem;
                    u.index = static_cast<uint32_t>(si);
                    u.streamout_only = false;
                    list.push_back(std::move(u));
                }
                auto& u = list[it->second];
                if (!inserted) ++u.sources;
                else u.sources = 1;
            }
        }
    }
    if (const char* all = std::getenv("NWIIU_SCAN_DUMP_ALL"); all != nullptr && *all != 0) {
        // Debug aid: NWIIU_SCAN_DUMP_ALL=dir writes every unique stage's program (file name: kind, archive, index, size, id).
        const auto dump = [&](const std::vector<UniqueStage>& list, const char* kind) {
            for (const auto& u : list) {
                std::ofstream f(std::string(all) + "/" + kind + "_" + u.archive + "_" + std::to_string(u.index) + "_" +
                                    std::to_string(u.program.size()) + "_" + shcache::program_id(u.program).hex() + ".bin",
                                std::ios::binary);
                f.write(reinterpret_cast<const char*>(u.program.data()), static_cast<std::streamsize>(u.program.size()));
            }
        };
        dump(vs_list, "vs");
        dump(ps_list, "ps");
    }
    rep.unique_vs = vs_list.size();
    rep.unique_ps = ps_list.size();

    // ---- harvest vertex inputs from journal sources
    const auto harvest = [&](const std::filesystem::path& dir,
                             std::vector<shcache::ShaderSource>& out) {
        std::vector<std::filesystem::path> blobs;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(dir / "src", ec), end; !ec && it != end;
             it.increment(ec)) {
            if (it->path().extension() == ".nwsrc") blobs.push_back(it->path());
        }
        std::sort(blobs.begin(), blobs.end());
        shcache::ShaderDiskCache disk(dir);
        for (const auto& b : blobs) {
            const std::string hex = b.stem().string();
            if (hex.size() != 32) continue;
            shcache::ShaderKey key;
            key.hi = std::strtoull(hex.substr(0, 16).c_str(), nullptr, 16);
            key.lo = std::strtoull(hex.substr(16).c_str(), nullptr, 16);
            shcache::ShaderSource s;
            if (disk.load_source(key, s)) out.push_back(std::move(s));
            else ++rep.blobs_failed;
        }
    };
    std::vector<shcache::ShaderSource> harvested;
    if (!opt.signatures_from.empty()) harvest(opt.signatures_from, harvested);
    rep.blobs_harvested = harvested.size();

    // per unique VS: distinct fetch programs and signature -> inputs
    struct VsWork {
        std::vector<std::vector<uint8_t>> fetches;
        std::map<std::vector<shcache::VertexSigEntry>, std::vector<LatteVertexInput>, SigLess> sigs;
        // layouts that came from the harvested signature file: never cut by max_vs_signatures_per_program
        // (the cap bounds the guessed layouts; a harvested one is a layout the game really used)
        std::set<std::vector<shcache::VertexSigEntry>, SigLess> pinned;
    };
    std::vector<VsWork> vs_work(vs_list.size());
    if (!harvested.empty()) {
        std::map<std::vector<uint8_t>, std::vector<size_t>> by_program;
        for (size_t i = 0; i < vs_list.size(); ++i) by_program[vs_list[i].program].push_back(i);
        std::set<std::pair<size_t, std::vector<uint8_t>>> fetch_seen;
        for (const auto& blob : harvested) {
            const auto it = by_program.find(blob.vs_program);
            if (it == by_program.end()) continue;
            for (const size_t vi : it->second) {
                try {
                    auto inputs = latte_vertex_inputs(blob.fetch_program,
                                                      pm4::vs_regs(vs_list[vi].obj));
                    auto sig = shcache::vertex_signature(inputs);
                    vs_work[vi].sigs.emplace(std::move(sig), std::move(inputs));
                    if (fetch_seen.insert({vi, blob.fetch_program}).second) {
                        vs_work[vi].fetches.push_back(blob.fetch_program);
                    }
                } catch (const std::exception& e) {
                    note_failure("harvest:VS#" + std::to_string(vi), first_line(e.what()));
                }
            }
        }
        for (auto& w : vs_work) std::sort(w.fetches.begin(), w.fetches.end());
    }

    // pmprep: signatures from a .nwsg file (fetch layouts keyed by program hash,
    // no programs and no src/ blobs): VS stages only (no fetch program, so no pairs).
    if (!opt.signatures_file.empty()) {
        std::vector<plist::SigRecord> sigs;
        const std::string why = plist::read_signatures(opt.signatures_file, sigs);
        if (!why.empty()) {
            note_failure("signatures-file", first_line(why.c_str()));
        }
        rep.sig_records = sigs.size();
        std::map<shcache::ShaderKey, std::vector<size_t>> by_id;
        for (size_t i = 0; i < vs_list.size(); ++i) by_id[shcache::program_id(vs_list[i].program)].push_back(i);
        if (vs_work.empty()) vs_work.resize(vs_list.size());
        for (const auto& rec : sigs) {
            const auto it = by_id.find(rec.vs_program);
            if (it == by_id.end()) continue;
            ++rep.sig_matched;
            for (const size_t vi : it->second) {
                auto sig = shcache::vertex_signature(rec.inputs);
                vs_work[vi].pinned.insert(sig);
                vs_work[vi].sigs.emplace(std::move(sig), rec.inputs);
            }
        }
    }

    // ---- K5-style verification against a journal
    if (!opt.verify_journal.empty()) {
        std::vector<shcache::ShaderSource> blobs;
        harvest(opt.verify_journal, blobs);
        std::map<std::vector<uint8_t>, std::vector<size_t>> vs_by_prog, ps_by_prog;
        for (size_t i = 0; i < vs_list.size(); ++i) vs_by_prog[vs_list[i].program].push_back(i);
        for (size_t i = 0; i < ps_list.size(); ++i) ps_by_prog[ps_list[i].program].push_back(i);
        for (const auto& blob : blobs) {
            ++rep.verify_blobs;
            const auto blob_key = shcache::content_key(blob.input(), stamp);
            const auto vit = vs_by_prog.find(blob.vs_program);
            const auto pit = ps_by_prog.find(blob.ps_program);
            bool vhit = false, phit = false, pair = false;
            if (vit != vs_by_prog.end()) {
                for (const size_t vi : vit->second) {
                    vhit = true;
                    if (pit == ps_by_prog.end()) continue;
                    for (const size_t pi : pit->second) {
                        phit = true;
                        const LatteShaderInput in{pm4::vs_regs(vs_list[vi].obj), vs_list[vi].program,
                                                  pm4::ps_regs(ps_list[pi].obj), ps_list[pi].program,
                                                  blob.fetch_program};
                        pair |= shcache::content_key(in, stamp) == blob_key;
                    }
                }
            }
            if (pit != ps_by_prog.end()) phit = true;
            if (vit != vs_by_prog.end() && pit != ps_by_prog.end() && !pair) {
                // both programs are known but the key differs: say which register words disagree (numbers only)
                std::string diff;
                const auto cmp = [&](const char* tag, std::span<const uint32_t> want, std::span<const uint32_t> have) {
                    if (want.size() != have.size()) {
                        diff += std::string(" ") + tag + "-regs-size " + std::to_string(want.size()) + "/" + std::to_string(have.size());
                        return;
                    }
                    size_t shown = 0;
                    for (size_t i = 0; i < want.size() && shown < 6; ++i) {
                        if (want[i] == have[i]) continue;
                        char buf[64];
                        std::snprintf(buf, sizeof buf, " %s[%zu]=%x/%x", tag, i, want[i], have[i]);
                        diff += buf;
                        ++shown;
                    }
                };
                cmp("vs", blob.vs_regs, pm4::vs_regs(vs_list[vit->second.front()].obj));
                cmp("ps", blob.ps_regs, pm4::ps_regs(ps_list[pit->second.front()].obj));
                if (diff.empty()) diff = " regs equal (fetch program or key stamp differs)";
                rep.verify_misses.push_back("pair vs=" + shcache::program_id(blob.vs_program).hex() + " ps=" +
                                            shcache::program_id(blob.ps_program).hex() + " journal/scanned:" + diff);
            }
            if (vit == vs_by_prog.end() || pit == ps_by_prog.end()) {
                if (vit == vs_by_prog.end()) dump_failed_program("miss_vs_" + shcache::program_id(blob.vs_program).hex(), blob.vs_program);
                if (pit == ps_by_prog.end()) dump_failed_program("miss_ps_" + shcache::program_id(blob.ps_program).hex(), blob.ps_program);
                // near miss: a scanned program with the same first 32 bytes (size / patched-tail differences)
                std::string near;
                const auto probe = [&](const std::vector<UniqueStage>& list, const std::vector<uint8_t>& want, const char* tag) {
                    for (const auto& u : list) {
                        if (u.program.size() < 32 || want.size() < 32 ||
                            !std::equal(want.begin(), want.begin() + 32, u.program.begin())) continue;
                        size_t common = 0;
                        while (common < want.size() && common < u.program.size() && want[common] == u.program[common]) ++common;
                        near += std::string(" ") + tag + "~" + u.archive + "#" + std::to_string(u.index) + " scanned=" +
                                std::to_string(u.program.size()) + " journal=" + std::to_string(want.size()) +
                                " common=" + std::to_string(common);
                        return;
                    }
                };
                if (vit == vs_by_prog.end()) probe(vs_list, blob.vs_program, "vs");
                if (pit == ps_by_prog.end()) probe(ps_list, blob.ps_program, "ps");
                rep.verify_misses.push_back((vit == vs_by_prog.end() ? "vs=" : "vs+ ") + shcache::program_id(blob.vs_program).hex() +
                                        (pit == ps_by_prog.end() ? " ps=" : " ps+ ") + shcache::program_id(blob.ps_program).hex() + near);
            }
            rep.verify_vs_hit += vhit ? 1 : 0;
            rep.verify_ps_hit += phit ? 1 : 0;
            rep.verify_pair_hit += pair ? 1 : 0;
        }
    }

    // ---- register variants: scanned vertex stages the game submits with a few register words changed
    if (!opt.emit_variants.empty() && !opt.verify_journal.empty()) {
        // a variant needs 1..kMaxVariantEdits edits (the reader's limit)
        const size_t max_words = std::clamp<size_t>(opt.variant_max_words, 1, plist::kMaxVariantEdits);
        std::vector<shcache::ShaderSource> blobs;
        harvest(opt.verify_journal, blobs);
        std::map<shcache::ShaderKey, std::vector<size_t>> by_id;
        for (size_t i = 0; i < vs_list.size(); ++i) by_id[shcache::program_id(vs_list[i].program)].push_back(i);
        std::vector<plist::VariantRecord> have;
        std::error_code exists_ec;
        if (std::filesystem::exists(opt.emit_variants, exists_ec)) {
            if (const auto why = plist::read_variants(opt.emit_variants, have); !why.empty()) {
                rep.emit_error = opt.emit_variants.string() + ": " + why + " (left unchanged)";
                note_failure("emit-variants", rep.emit_error);
                return rep;
            }
        }
        for (const auto& blob : blobs) {
            const auto it = by_id.find(shcache::program_id(blob.vs_program));
            if (it == by_id.end()) continue;
            try {
                const auto sig = shcache::vertex_signature(latte_vertex_inputs(blob.fetch_program, blob.vs_regs));
                const auto want = shcache::vs_stage_id(blob.vs_program, blob.vs_regs, sig);
                bool exact = false;
                std::optional<std::vector<std::pair<uint32_t, uint32_t>>> best;
                for (const size_t vi : it->second) {
                    const auto regs = pm4::vs_regs(vs_list[vi].obj);
                    exact |= shcache::vs_stage_id(vs_list[vi].program, regs, sig) == want;
                    const auto d = plist::diff_words(regs, blob.vs_regs, max_words);
                    if (d && (!best || d->size() < best->size())) best = d;
                }
                if (exact || !best || best->empty()) continue;
                have.push_back({want, shcache::program_id(blob.vs_program), std::move(*best)});
                ++rep.variants_emitted;
            } catch (const std::exception&) {
            }
        }
        // pixel variants: a journal blob whose pixel program is scanned but whose (program, registers, cube) id no
        // scanned register set gives (the runtime's ps_full): the edits that turn the closest scanned set into it
        std::map<shcache::ShaderKey, std::vector<size_t>> ps_by_id;
        for (size_t i = 0; i < ps_list.size(); ++i) ps_by_id[shcache::ps_stage_id(ps_list[i].program)].push_back(i);
        for (const auto& blob : blobs) {
            const auto it = ps_by_id.find(shcache::ps_stage_id(blob.ps_program));
            if (it == ps_by_id.end()) continue;
            try {
                const uint32_t cube = blob.has_cube ? blob.ps_cube_mask : 0;
                const auto want = shcache::ps_stage_full_id(blob.ps_program, blob.ps_regs, cube);
                bool exact = false;
                std::optional<std::vector<std::pair<uint32_t, uint32_t>>> best;
                for (const size_t pi : it->second) {
                    const auto regs = pm4::ps_regs(ps_list[pi].obj);
                    exact |= shcache::ps_stage_full_id(ps_list[pi].program, regs, cube) == want;
                    const auto d = plist::diff_words(regs, blob.ps_regs, max_words);
                    if (d && (!best || d->size() < best->size())) best = d;
                }
                if (exact || !best || best->empty()) continue;
                plist::VariantRecord rec{want, shcache::ps_stage_id(blob.ps_program), std::move(*best)};
                rec.pixel = true;
                rec.cube = cube;
                have.push_back(std::move(rec));
                ++rep.variants_emitted;
            } catch (const std::exception&) {
            }
        }
        if (!plist::write_variants(opt.emit_variants, have)) {
            rep.emit_error = "write " + opt.emit_variants.string() + " failed";
            note_failure("emit-variants", rep.emit_error);
        }
        return rep;  // harvest mode: no translation, no cache writes
    }
    std::vector<plist::VariantRecord> pixel_variants;  // applied to the PS catalog once it is filled
    if (!opt.variants_file.empty()) {
        std::vector<plist::VariantRecord> variants;
        if (const auto why = plist::read_variants(opt.variants_file, variants); !why.empty()) {
            note_failure("variants-file", first_line(why.c_str()));
            variants.clear();
        }
        rep.variants_loaded = variants.size();
        for (auto& v : variants) {
            if (v.pixel) pixel_variants.push_back(std::move(v));
        }
        variants.erase(std::remove_if(variants.begin(), variants.end(), [](const plist::VariantRecord& v) { return v.pixel; }),
                       variants.end());
        std::map<shcache::ShaderKey, std::vector<size_t>> by_id;
        const size_t base_count = vs_list.size();
        for (size_t i = 0; i < base_count; ++i) by_id[shcache::program_id(vs_list[i].program)].push_back(i);
        if (vs_work.size() < vs_list.size()) vs_work.resize(vs_list.size());
        for (const auto& rec : variants) {
            const auto miss = [&](const std::string& why) {
                rep.variant_misses.push_back(rec.vs_id.hex() + " base " + rec.base_program.hex() + ": " + why);
            };
            const auto it = by_id.find(rec.base_program);
            if (it == by_id.end()) {
                miss("base program not in the scanned dump");
                continue;
            }
            bool built = false;
            size_t layouts = 0;  // (scanned stage, harvested layout) pairs tried
            bool out_of_range = false;
            for (const size_t vi : it->second) {
                for (const auto& [sig, inputs] : vs_work[vi].sigs) {
                    pm4::ShaderObject obj = vs_list[vi].obj;
                    bool in_range = true;
                    for (const auto& [idx, value] : rec.edits) {
                        if (idx >= pm4::kVsRegWords) { in_range = false; break; }
                        obj.words[idx] = value;
                    }
                    if (!in_range) { out_of_range = true; continue; }
                    ++layouts;
                    if (!(shcache::vs_stage_id(vs_list[vi].program, pm4::vs_regs(obj), sig) == rec.vs_id)) continue;
                    StageId id{obj.words, vs_list[vi].program};
                    id.words[obj.ptr_word] = 0;
                    const auto [pos, fresh] = vs_index.emplace(std::move(id), vs_list.size());
                    if (!fresh) {
                        // same edited words already built for another vertex layout: add this layout to that stage
                        vs_work[pos->second].sigs.emplace(sig, inputs);
                        vs_work[pos->second].pinned.insert(sig);
                        built = true;
                        ++rep.variants_built;
                        break;
                    }
                    UniqueStage u;
                    u.obj = std::move(obj);
                    u.program = vs_list[vi].program;
                    u.archive = "variant";
                    u.index = static_cast<uint32_t>(vs_list.size());
                    u.streamout_only = false;
                    u.sources = 1;
                    vs_list.push_back(std::move(u));
                    VsWork w;
                    w.sigs.emplace(sig, inputs);
                    vs_work.push_back(std::move(w));
                    built = true;
                    ++rep.variants_built;
                    break;
                }
                if (built) break;
            }
            if (built) continue;
            if (out_of_range && layouts == 0) miss("edit word out of range");
            else if (layouts == 0) miss("no harvested vertex layout for the base program (signature file)");
            else miss("no harvested vertex layout gives the id (" + std::to_string(layouts) + " tried)");
        }
        rep.unique_vs = vs_list.size();
    }

    // ---- translation jobs
    std::vector<ManifestEntry> manifest;
    std::mutex mu;
    std::atomic<uint64_t> stage_writes{0};
    std::atomic<bool> stop{false};
    const auto fail = [&](const std::string& where, const std::string& what) {
        std::lock_guard lock(mu);
        note_failure(where, first_line(what.c_str()));
    };
    for (const auto& u : vs_list) rep.streamout_skipped += (opt.profile.skip_streamout && u.streamout_only) ? 1 : 0;

    if (opt.dry_run) {
        if (manifest_out != nullptr) *manifest_out = {};
        return rep;
    }

    shcache::ShaderCache cache(opt.cache_dir, stamp, nullptr, false);
    cache.set_stage_translators(opt.stages);
    auto& disk = cache.disk();
    const auto note_write = [&] {
        const uint64_t n = ++stage_writes;
        if (opt.test_stop_after_stage_writes != 0 && n >= opt.test_stop_after_stage_writes) {
            stop = true;
        }
    };

    // PS stages
    struct PsResult { std::string key, status; };
    std::vector<PsResult> ps_res(ps_list.size());
    if (opt.ps_catalog != nullptr) {
        for (size_t i = 0; i < ps_list.size(); ++i) {
            const auto regs = pm4::ps_regs(ps_list[i].obj);
            plist::PsVariant v{ps_list[i].program, std::vector<uint32_t>(regs.begin(), regs.end())};
            auto& vec = opt.ps_catalog->by_id[shcache::ps_stage_id(ps_list[i].program)];
            bool dup = false;
            for (const auto& have : vec) {
                dup = dup || (have.program == v.program && have.regs == v.regs);
            }
            if (!dup) {
                vec.push_back(std::move(v));
                ++rep.ps_catalog;
            }
            ps_res[i] = {"-", "catalog"};
        }
    }
    // pixel register variants: scanned PS register sets with the named words changed, kept when the id matches
    for (const auto& rec : pixel_variants) {
        const auto miss = [&](const std::string& why) {
            rep.variant_misses.push_back(rec.vs_id.hex() + " base " + rec.base_program.hex() + ": " + why);
        };
        if (opt.ps_catalog == nullptr) {
            miss("pixel variants need the first-launch PS catalog");
            continue;
        }
        const auto it = opt.ps_catalog->by_id.find(rec.base_program);
        if (it == opt.ps_catalog->by_id.end()) {
            miss("base program not in the scanned dump");
            continue;
        }
        bool built = false, out_of_range = false;
        const size_t sets = it->second.size();
        for (size_t k = 0; k < sets && !built; ++k) {
            plist::PsVariant v = it->second[k];  // copy: the catalog vector grows below
            bool in_range = true;
            for (const auto& [idx, value] : rec.edits) {
                if (idx >= v.regs.size()) { in_range = false; break; }
                v.regs[idx] = value;
            }
            if (!in_range) { out_of_range = true; continue; }
            if (!(shcache::ps_stage_full_id(v.program, v.regs, rec.cube) == rec.vs_id)) continue;
            auto& vec = opt.ps_catalog->by_id[rec.base_program];
            bool dup = false;
            for (const auto& have : vec) dup = dup || (have.program == v.program && have.regs == v.regs);
            if (!dup) vec.push_back(std::move(v));
            built = true;
            ++rep.variants_built;
        }
        if (!built) {
            miss(out_of_range ? "edit word out of range"
                                           : "no scanned register set gives the id (" + std::to_string(sets) + " tried)");
        }
    }
    parallel_for(opt.ps_catalog != nullptr ? 0 : ps_list.size(), opt.threads, [&](size_t i) {
        if (stop) { ps_res[i] = {"-", "interrupted"}; return; }
        const auto key = shcache::ps_stage_key(ps_list[i].program, stamp);
        ps_res[i].key = key.hex();
        LatteStage st;
        if (disk.load_stage(key, st) == shcache::ShaderDiskCache::Load::hit) {
            ps_res[i].status = "cached";
            return;
        }
        try {
            st = opt.stages.pixel(ps_list[i].program, {}, 0);
            disk.store_stage(key, st);
            note_write();
            ps_res[i].status = "ok";
            if (const auto why = scan_msl_write(st, false, "ps_" + ps_list[i].archive + "_" +
                                                               std::to_string(ps_list[i].index));
                !why.empty()) {
                fail(ps_list[i].archive + ":PS#" + std::to_string(ps_list[i].index), why);
            }
        } catch (const std::exception& e) {
            ps_res[i].status = "failed";
            fail(ps_list[i].archive + ":PS#" + std::to_string(ps_list[i].index), e.what());
            dump_failed_program(ps_list[i].archive + "_PS" + std::to_string(ps_list[i].index), ps_list[i].program);
        }
    });

    // VS stages (per signature; conformance-only when none is known)
    struct VsJob { size_t vs; std::vector<LatteVertexInput> inputs; std::vector<shcache::VertexSigEntry> sig; bool conformance; };
    std::vector<VsJob> vs_jobs;
    for (size_t i = 0; i < vs_list.size(); ++i) {
        if (opt.profile.skip_streamout && vs_list[i].streamout_only) continue;
        size_t taken = 0, pushed = 0;
        for (const auto& [sig, inputs] : vs_work[i].sigs) {
            if (vs_work[i].pinned.count(sig) == 0 && taken++ >= opt.profile.max_vs_signatures_per_program) continue;
            vs_jobs.push_back({i, inputs, sig, false});
            ++pushed;
        }
        if (pushed == 0 && opt.conformance) vs_jobs.push_back({i, {}, {}, true});
    }
    progress_add(0, vs_jobs.size());
    const std::function<void(uint64_t, uint64_t)> progress_fn = progress_add;
    struct VsResult { std::string key, status; };
    std::vector<VsResult> vs_res(vs_jobs.size());
    std::atomic<size_t> vs_translated{0}, vs_cached{0}, vs_conf{0};
    parallel_for(vs_jobs.size(), opt.threads, [&](size_t j) {
        const auto& job = vs_jobs[j];
        const auto& u = vs_list[job.vs];
        struct Tick {
            const std::function<void(uint64_t, uint64_t)>& f;
            ~Tick() { f(1, 0); }
        } tick{progress_fn};
        if (stop) { vs_res[j] = {"-", "interrupted"}; return; }
        const auto regs = pm4::vs_regs(u.obj);
        const auto key = shcache::vs_stage_key(u.program, regs, job.sig, stamp);
        vs_res[j].key = job.conformance ? "-" : key.hex();
        try {
            if (job.conformance) {
                const auto st = opt.stages.vertex(u.program, regs, job.inputs);
                vs_res[j].status = "conformance";
                ++vs_conf;
                if (const auto why = scan_msl_write(st, true, "vs_" + u.archive + "_" + std::to_string(u.index));
                    !why.empty()) {
                    fail(u.archive + ":VS#" + std::to_string(u.index), why);
                }
                return;
            }
            LatteStage st;
            if (disk.load_stage(key, st) == shcache::ShaderDiskCache::Load::hit) {
                vs_res[j].status = "cached";
                ++vs_cached;
                return;
            }
            st = opt.stages.vertex(u.program, regs, job.inputs);
            disk.store_stage(key, st);
            note_write();
            vs_res[j].status = "ok";
            ++vs_translated;
        } catch (const std::exception& e) {
            vs_res[j].status = "failed";
            fail(u.archive + ":VS#" + std::to_string(u.index), e.what());
        }
    });

    // pmprep: stage index (stamp-free id -> stamped stage key) so a pipeline list
    // from another box resolves against these stages without src/ blobs.
    if (opt.write_index && !stop) {
        plist::StageIndex idx;
        idx.load(plist::StageIndex::path(opt.cache_dir), stamp);  // keep earlier entries
        for (size_t i = 0; i < ps_list.size(); ++i) {
            if (ps_res[i].status != "ok" && ps_res[i].status != "cached") continue;
            idx.set_ps(shcache::ps_stage_id(ps_list[i].program),
                       shcache::ps_stage_key(ps_list[i].program, stamp));
        }
        for (size_t j = 0; j < vs_jobs.size(); ++j) {
            if (vs_jobs[j].conformance) continue;
            if (vs_res[j].status != "ok" && vs_res[j].status != "cached") continue;
            const auto& u = vs_list[vs_jobs[j].vs];
            const auto regs = pm4::vs_regs(u.obj);
            idx.set_vs(shcache::vs_stage_id(u.program, regs, vs_jobs[j].sig),
                       shcache::vs_stage_key(u.program, regs, vs_jobs[j].sig, stamp));
        }
        rep.index_entries = idx.size();
        idx.save(plist::StageIndex::path(opt.cache_dir), stamp);
    }

    // pair entries from known fetch programs
    struct PairJob { size_t vs, ps; const std::vector<uint8_t>* fetch; };
    std::vector<PairJob> pair_jobs;
    if (opt.write_pairs) {
        for (const auto& [v, p] : pair_set) {
            size_t taken = 0;
            for (const auto& f : vs_work[v].fetches) {
                if (taken++ >= opt.profile.max_vs_signatures_per_program) break;
                pair_jobs.push_back({v, p, &f});
            }
        }
    }
    struct PairResult { std::string key, status; };
    std::vector<PairResult> pair_res(pair_jobs.size());
    std::atomic<size_t> pair_written{0}, pair_cached{0};
    parallel_for(pair_jobs.size(), opt.threads, [&](size_t j) {
        const auto& job = pair_jobs[j];
        if (stop) { pair_res[j] = {"-", "interrupted"}; return; }
        const auto& v = vs_list[job.vs];
        const auto& p = ps_list[job.ps];
        const LatteShaderInput in{pm4::vs_regs(v.obj), v.program, pm4::ps_regs(p.obj), p.program,
                                  *job.fetch};
        const auto key = shcache::content_key(in, stamp);
        pair_res[j].key = key.hex();
        const bool had = std::filesystem::exists(opt.cache_dir / "tr" / (key.hex() + ".nwtr"));
        try {
            (void)cache.translate(in);
            pair_res[j].status = had ? "cached" : "ok";
            ++(had ? pair_cached : pair_written);
        } catch (const std::exception& e) {
            pair_res[j].status = "failed";
            fail(v.archive + ":PAIR#" + std::to_string(v.index), e.what());
        }
    });

    for (const auto& r : ps_res) {
        rep.ps_translated += r.status == "ok";
        rep.ps_cached += r.status == "cached";
    }
    rep.vs_translated = vs_translated;
    rep.vs_cached = vs_cached;
    rep.vs_conformance = vs_conf;
    for (const auto& j : vs_jobs) rep.vs_no_signature += j.conformance ? 1 : 0;
    rep.pair_written = pair_written;
    rep.pair_cached = pair_cached;
    rep.stage_writes = stage_writes;
    rep.interrupted = stop;

    // failures were appended from several threads: make them deterministic
    std::sort(rep.failures.begin(), rep.failures.end(), [](const Failure& a, const Failure& b) {
        return std::tie(a.where, a.message) < std::tie(b.where, b.message);
    });
    {
        // rebuild group counters from the sorted list
        rep.failure_groups.clear();
        rep.failure_sample.clear();
        for (const auto& f : rep.failures) {
            const auto g = normalise_failure(f.message);
            ++rep.failure_groups[g];
            rep.failure_sample.emplace(g, f.message);
        }
    }

    // manifest (deterministic order)
    for (size_t i = 0; i < ps_list.size(); ++i) {
        manifest.push_back({"PS", ps_list[i].archive, ps_list[i].index, ps_res[i].key,
                            ps_res[i].status, ps_list[i].sources});
    }
    for (size_t j = 0; j < vs_jobs.size(); ++j) {
        const auto& u = vs_list[vs_jobs[j].vs];
        manifest.push_back({"VS", u.archive, u.index, vs_res[j].key, vs_res[j].status, u.sources});
    }
    for (size_t i = 0; i < vs_list.size(); ++i) {
        if (opt.profile.skip_streamout && vs_list[i].streamout_only) {
            manifest.push_back({"VS", vs_list[i].archive, vs_list[i].index, "-",
                                "skipped_streamout", vs_list[i].sources});
        }
    }
    for (size_t j = 0; j < pair_jobs.size(); ++j) {
        const auto& u = vs_list[pair_jobs[j].vs];
        manifest.push_back({"PAIR", u.archive, u.index, pair_res[j].key, pair_res[j].status, 1});
    }
    std::stable_sort(manifest.begin(), manifest.end(), [](const auto& a, const auto& b) {
        return std::tie(a.kind, a.archive, a.index, a.key) <
               std::tie(b.kind, b.archive, b.index, b.key);
    });
    if (opt.write_reports) {
        write_text_atomic(opt.cache_dir / "scan" / "manifest.nwsm", write_manifest(manifest));
        write_text_atomic(opt.cache_dir / "scan" / "report.txt", rep.text());
    }
    if (manifest_out != nullptr) *manifest_out = std::move(manifest);
    return rep;
}

}  // namespace nwii::runtime::scan
