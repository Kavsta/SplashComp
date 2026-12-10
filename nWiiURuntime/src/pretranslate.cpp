#include "runtime/pretranslate.h"

#include "runtime/latte_shader.h"
#include "runtime/msl_convert.h"
#include "runtime/shader_optimizer.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <set>
#include <thread>

namespace nwii::runtime::pretranslate {
namespace {

uint64_t dir_bytes(const std::filesystem::path& d) {
    uint64_t n = 0;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_regular_file(e2)) n += it->file_size(e2);
    }
    return n;
}

struct Counts {
    std::atomic<uint64_t> msl_new{0}, msl_cached{0}, failed{0}, ps_translated{0};
};

// Fragment MSL entries, one per pipeline state the stage can meet. The steps and
// their order are the pipeline build's (splash_gpu.h): strip the injected depth
// write unless the pipeline keeps it (only possible with a depth target), fold the
// alpha test constant (on = the pipeline's alpha test is not switched off), run
// the optimizer, convert with the frag_depth flag = has depth target. The cache
// keys come from the same msl:: functions the build calls.
void fragment_msl(const std::filesystem::path& dir, const std::vector<uint32_t>& spirv,
                  uint32_t samplers, const Options& o, Counts& c) {
    const bool optimize = o.optimize_fragments &&
        msl::color_splash_card_fragment(spirv) == msl::ColorSplashCardFragment::none;
    struct Base {
        std::vector<uint32_t> spv;
        bool needs_depth;
    };
    std::vector<Base> bases;
    if (msl::fragdepth_is_fragcoord_z_only(spirv)) {
        bases.push_back({spirv, true});                                // kept (depth target required)
        bases.push_back({msl::strip_injected_fragdepth(spirv), false});  // stripped
    } else {
        bases.push_back({spirv, false});
    }
    std::set<std::string> seen;
    const auto one = [&](const std::vector<uint32_t>& spv, bool has_depth) {
        const bool opt_cached = optimize && o.opt_cache;
        std::vector<uint32_t> optimized;
        const std::vector<uint32_t>* final_spv = &spv;
        if (optimize && !opt_cached) {
            optimized = spirvopt::optimize_fragment(spv);
            final_spv = &optimized;
        }
        const std::string key = opt_cached
                                    ? msl::opt_cache_key(spv, msl::Stage::fragment, samplers, has_depth)
                                    : msl::cache_key(*final_spv, msl::Stage::fragment, samplers,
                                                     msl::Backend::metal, has_depth);
        if (!seen.insert(key).second) return;
        if (msl::load_cached(dir, key)) {
            c.msl_cached.fetch_add(1);
            return;
        }
        if (opt_cached) {
            (void)msl::convert_cached_optimized(dir, spv, msl::Stage::fragment, samplers, has_depth,
                                                &spirvopt::optimize_fragment);
        } else {
            (void)msl::convert_cached(dir, *final_spv, msl::Stage::fragment, samplers, has_depth);
        }
        c.msl_new.fetch_add(1);
    };
    for (const auto& b : bases) {
        for (const bool has_depth : {true, false}) {
            if (b.needs_depth && !has_depth) continue;
            if (o.alpha_fold) {
                for (const bool alpha_off : {false, true}) {
                    one(msl::fold_alpha_test(b.spv, !alpha_off, kLatteAlphaFoldSpecId), has_depth);
                }
            } else {
                one(b.spv, has_depth);
            }
        }
    }
}

void vertex_msl(const std::filesystem::path& dir, const std::vector<uint32_t>& spirv, uint32_t samplers,
                Counts& c) {
    const auto key = msl::cache_key(spirv, msl::Stage::vertex, samplers);
    if (msl::load_cached(dir, key)) {
        c.msl_cached.fetch_add(1);
        return;
    }
    (void)msl::convert_cached(dir, spirv, msl::Stage::vertex, samplers);
    c.msl_new.fetch_add(1);
}

}  // namespace

bool enabled() {
    const char* v = std::getenv("NWIIU_SHADER_PRETRANSLATE");
    return v != nullptr && v[0] == '1';
}

unsigned threads_from_env() {
    const char* v = std::getenv("NWIIU_SHADER_PRETRANSLATE_THREADS");
    return v != nullptr ? static_cast<unsigned>(std::strtoul(v, nullptr, 10)) : 0u;
}

Options options_from_env(shcache::ShaderCache& cache) {
    Options o;
    o.disk = &cache.disk();
    o.stamp = cache.stamp();
    o.stages = cache.stage_translators();
    o.threads = threads_from_env();
    const char* m = std::getenv("NWIIU_SHADER_PRETRANSLATE_MSL");  // 0 = stages only
    o.msl = msl::selected_backend() == msl::Backend::metal && !(m != nullptr && m[0] == '0');
    o.alpha_fold = latte_alpha_fold_enabled();
    o.optimize_fragments = spirvopt::enabled() && spirvopt::available();
    o.opt_cache = msl::opt_cache_enabled();
    return o;
}

Result run(const Options& o) {
    Result r;
    if (o.disk == nullptr) return r;
    const auto t0 = std::chrono::steady_clock::now();
    const auto dir = o.disk->dir();
    const uint64_t st0 = dir_bytes(dir / "st"), msl0 = dir_bytes(dir / "msl");

    // Jobs: scanned PS variants at cube mask 0, list-named PS stages, scan-built VS stages.
    struct Job {
        enum Kind { ps_variant, ps_stage, vs_stage } kind;
        const plist::PsVariant* variant = nullptr;
        uint32_t cube = 0;
        shcache::ShaderKey key;
    };
    std::vector<Job> jobs;
    std::set<shcache::ShaderKey> ps_seen;
    std::set<uint32_t> masks(o.cube_masks.begin(), o.cube_masks.end());
    masks.insert(0);
    if (o.catalog != nullptr) {
        for (const auto& [id, variants] : o.catalog->by_id) {
            for (const auto& v : variants) {
                ++r.ps_variants;
                for (const uint32_t mask : masks) {
                    const auto key = shcache::ps_stage_key(v.program, o.stamp, v.regs, mask);
                    if (ps_seen.insert(key).second) jobs.push_back({Job::ps_variant, &v, mask, key});
                }
            }
        }
    }
    r.masks = masks.size();
    for (const auto& k : o.ps_stage_keys) {
        if (ps_seen.insert(k).second) jobs.push_back({Job::ps_stage, nullptr, 0, k});
    }
    r.ps_stages = jobs.size();
    for (const auto& k : o.vs_stage_keys) jobs.push_back({Job::vs_stage, nullptr, 0, k});
    r.vs_stages = o.vs_stage_keys.size();
    if (o.progress_total != nullptr) o.progress_total->store(jobs.size());
    if (o.progress_done != nullptr) o.progress_done->store(0);

    Counts c;
    std::atomic<size_t> next{0};
    std::atomic<bool> cancelled{false};
    const auto worker = [&] {
        for (;;) {
            const size_t i = next.fetch_add(1);
            if (i >= jobs.size()) return;
            if (o.cancel != nullptr && o.cancel->load(std::memory_order_acquire)) {
                cancelled.store(true);
            } else if (!cancelled.load()) {
                const Job& j = jobs[i];
                try {
                    LatteStage st;
                    if (j.kind == Job::ps_variant) {
                        if (o.disk->load_stage(j.key, st) != shcache::ShaderDiskCache::Load::hit) {
                            st = o.stages.pixel(j.variant->program, j.variant->regs, j.cube);
                            o.disk->store_stage(j.key, st);
                            c.ps_translated.fetch_add(1);
                        }
                    } else if (o.msl) {
                        // list-named PS stages and VS stages exist already (prewarm / scan wrote
                        // them); only their MSL can be missing. Nothing is translated for them.
                        if (o.disk->load_stage(j.key, st) != shcache::ShaderDiskCache::Load::hit) st = {};
                    }
                    if (o.msl && !st.spirv.empty()) {
                        if (j.kind == Job::vs_stage) {
                            vertex_msl(dir, st.spirv, static_cast<uint32_t>(st.sampler_slots.size()), c);
                        } else {
                            fragment_msl(dir, st.spirv, static_cast<uint32_t>(st.sampler_slots.size()), o, c);
                        }
                    }
                } catch (const std::exception& e) {
                    c.failed.fetch_add(1);
                    std::fprintf(stderr, "SHADER-PRETRANSLATE job %zu failed: %s\n", i, e.what());
                }
            }
            if (o.progress_done != nullptr) o.progress_done->fetch_add(1, std::memory_order_relaxed);
        }
    };
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    const unsigned n = std::max(1u, o.threads != 0 ? o.threads : std::min(4u, hw > 2 ? hw - 2 : 1u));
    std::vector<std::thread> pool;
    for (unsigned i = 1; i < n; ++i) pool.emplace_back(worker);
    worker();
    for (auto& t : pool) t.join();

    r.ps_translated = c.ps_translated;
    r.msl_new = c.msl_new;
    r.msl_cached = c.msl_cached;
    r.failed = c.failed;
    r.cancelled = cancelled.load();
    r.bytes_st = dir_bytes(dir / "st") - std::min(st0, dir_bytes(dir / "st"));
    r.bytes_msl = dir_bytes(dir / "msl") - std::min(msl0, dir_bytes(dir / "msl"));
    r.ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - t0).count());
    return r;
}

std::string log_line(const Result& r, uint64_t vs_programs) {
    char buf[512];
    std::snprintf(buf, sizeof buf,
                  "SHADER-PRETRANSLATE ps_variants=%llu masks=%llu ps_stages=%llu ps_translated=%llu vs_stages=%llu "
                  "vs_programs=%llu msl_new=%llu msl_cached=%llu failed=%llu ms=%llu bytes_st=%llu "
                  "bytes_msl=%llu cancelled=%d",
                  static_cast<unsigned long long>(r.ps_variants), static_cast<unsigned long long>(r.masks),
                  static_cast<unsigned long long>(r.ps_stages),
                  static_cast<unsigned long long>(r.ps_translated), static_cast<unsigned long long>(r.vs_stages),
                  static_cast<unsigned long long>(vs_programs), static_cast<unsigned long long>(r.msl_new),
                  static_cast<unsigned long long>(r.msl_cached), static_cast<unsigned long long>(r.failed),
                  static_cast<unsigned long long>(r.ms), static_cast<unsigned long long>(r.bytes_st),
                  static_cast<unsigned long long>(r.bytes_msl), r.cancelled ? 1 : 0);
    return buf;
}

std::string marker(const std::string& scan_marker, const Options& o) {
    char buf[160];
    std::snprintf(buf, sizeof buf, "NWPT %u msl=%d alpha=%d opt=%d optc=%d optv=%u conv=%u\n", kVersion, o.msl ? 1 : 0,
                  o.alpha_fold ? 1 : 0, o.optimize_fragments ? 1 : 0, o.opt_cache ? 1 : 0, msl::kOptimizerVersion,
                  msl::kConverterVersion);
    return scan_marker + buf;
}

std::filesystem::path marker_path(const std::filesystem::path& cache_dir) {
    return cache_dir / "scan" / "pretranslate.nwsk";
}

bool needs_run(const std::filesystem::path& cache_dir, const std::string& want) {
    std::ifstream in(marker_path(cache_dir), std::ios::binary);
    if (!in) return true;
    std::string have((std::istreambuf_iterator<char>(in)), {});
    return have != want;
}

bool write_marker(const std::filesystem::path& cache_dir, const std::string& want) {
    std::error_code ec;
    std::filesystem::create_directories(marker_path(cache_dir).parent_path(), ec);
    std::ofstream out(marker_path(cache_dir), std::ios::binary | std::ios::trunc);
    out << want;
    return static_cast<bool>(out);
}

}  // namespace nwii::runtime::pretranslate
