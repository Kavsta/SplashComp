#pragma once

// gbuf NWIIU_PASS_TRACE=<lo>-<hi>[,<lo>-<hi>..] (diagnostic, default off): what the GPU
// stream does per frame, to classify render passes and blits.
//
// For every stream batch (one command buffer) flushed in the swap range:
//   PT swap=<s> b=<batch> why=<flush reason> ent=<entries> draws=<n> bytes=<arena>
//   PT  P <c0,c1,..|d> <w>x<h> ls=<load+store per colour>|d<LS>s<LS> n=<draws>
//        samp=<ids sampled in the pass> end=<why the pass ended>
//   PT  K <src>-><dst> <w>x<h> why=<copy reason>      (one blit encoder each)
//   PT  X <id> / Z <id>                              (standalone clear passes)
// and one line per blit outside the stream (texture uploads, downloads, mips):
//   PB swap=<s> <kind> id=<n> bytes=<n>
// Texture ids are small per-process numbers (handles can be reused after a
// release, so an id is "this handle", not "this guest surface").
//
// The pass/step logic stays in gpu_stream.h; this header only formats, so it
// is unit-tested without a GPU (gpu_pass_trace_test).

#include "runtime/gpu_stream.h"

#include <cstdint>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nwii::runtime::passtrace {

struct Range {
    bool on{};
    std::vector<std::pair<uint32_t, uint32_t>> spans;  // inclusive
    bool contains(uint32_t swap) const {
        if (!on) return false;
        for (const auto& [lo, hi] : spans)
            if (swap >= lo && swap <= hi) return true;
        return false;
    }
};

// "lo-hi[,lo-hi...]" (decimal, inclusive); anything malformed = off.
inline Range parse_range(const char* text) {
    Range r;
    if (text == nullptr || text[0] == '\0') return r;
    const char* p = text;
    while (true) {
        char* end = nullptr;
        const unsigned long a = std::strtoul(p, &end, 10);
        if (end == p || *end != '-') return {};
        const char* rest = end + 1;
        const unsigned long b = std::strtoul(rest, &end, 10);
        if (end == rest || b < a || (*end != '\0' && *end != ',')) return {};
        r.spans.emplace_back(static_cast<uint32_t>(a), static_cast<uint32_t>(b));
        if (*end == '\0') break;
        p = end + 1;
    }
    r.on = !r.spans.empty();
    return r;
}

class Ids {
public:
    uint32_t id(stream::Handle h) {
        if (h == nullptr) return 0;
        auto [it, fresh] = map_.try_emplace(h, next_);
        if (fresh) ++next_;
        return it->second;
    }
private:
    std::unordered_map<stream::Handle, uint32_t> map_;
    uint32_t next_{1};
};

inline const char* copy_why_name(stream::CopyWhy w) {
    switch (w) {
    case stream::CopyWhy::rt_snapshot: return "rtsnap";
    case stream::CopyWhy::depth_snapshot: return "dsnap";
    case stream::CopyWhy::surface_copy: return "gx2copy";
    case stream::CopyWhy::depth_copy: return "dcopy";
    case stream::CopyWhy::depth_array: return "darray";
    case stream::CopyWhy::unknown: break;
    }
    return "?";
}

namespace detail {
inline void add_num(std::string& s, uint32_t v) { s += std::to_string(v); }
inline char load_char(bool clear) { return clear ? 'C' : 'L'; }
inline char store_char(bool dont_care) { return dont_care ? 'D' : 'S'; }
}  // namespace detail

// Lines (without the "PT " prefix and newline) for one planned batch.
inline std::vector<std::string> format_plan(const stream::Stream& s,
                                            const std::vector<stream::Step>& plan,
                                            Ids& ids) {
    using stream::StepKind;
    std::vector<std::string> out;
    const auto& draws = s.draws();
    const auto& tex = s.tex_pool();
    for (size_t i = 0; i < plan.size(); ++i) {
        const auto& step = plan[i];
        switch (step.kind) {
        case StepKind::begin_pass: {
            const auto& rec = draws[step.draw];
            std::string line = " P ";
            for (uint32_t c = 0; c < rec.color_count; ++c) {
                if (c != 0) line += ',';
                detail::add_num(line, ids.id(rec.colors[c]));
            }
            if (rec.depth != nullptr) {
                line += "|d";
                detail::add_num(line, ids.id(rec.depth));
            }
            line += ' ';
            detail::add_num(line, rec.width);
            line += 'x';
            detail::add_num(line, rec.height);
            line += " ls=";
            for (uint32_t c = 0; c < rec.color_count; ++c) {
                line += detail::load_char((step.color_clear_mask >> c) & 1u);
                line += detail::store_char((step.color_dont_store_mask >> c) & 1u);
            }
            if (rec.depth != nullptr) {
                line += "|d";
                line += detail::load_char(step.depth_clear.depth);
                line += detail::store_char(step.depth_dont_store);
                line += 's';
                line += detail::load_char(step.depth_clear.stencil);
                line += detail::store_char(step.stencil_dont_store);
            }
            // draws + sampled set up to the matching end_pass
            uint32_t n = 0;
            std::vector<uint32_t> sampled;
            size_t j = i + 1;
            for (; j < plan.size() && plan[j].kind != StepKind::end_pass; ++j) {
                if (plan[j].kind != StepKind::draw) continue;
                ++n;
                const auto& d = draws[plan[j].draw];
                for (uint32_t k = 0; k < d.vs_count + d.ps_count; ++k) {
                    const uint32_t at = k < d.vs_count ? d.vs_first + k
                                                       : d.ps_first + (k - d.vs_count);
                    const uint32_t id = ids.id(tex[at]);
                    bool seen = false;
                    for (auto v : sampled) seen = seen || v == id;
                    if (!seen) sampled.push_back(id);
                }
            }
            line += " n=";
            detail::add_num(line, n);
            line += " samp=";
            for (size_t k = 0; k < sampled.size(); ++k) {
                if (k != 0) line += ',';
                detail::add_num(line, sampled[k]);
            }
            if (sampled.empty()) line += '-';
            // why the pass ended: look at the step after its end_pass
            const char* end = "batch";
            if (j + 1 < plan.size()) {
                const auto& next = plan[j + 1];
                if (next.kind == StepKind::copy) end = "copy";
                else if (next.kind == StepKind::clear_pass ||
                         next.kind == StepKind::clear_depth_pass) end = "clear";
                else if (next.kind == StepKind::begin_pass) {
                    const auto& nd = draws[next.draw];
                    end = stream::detail::same_attachments(rec, nd) ? "same" : "attach";
                }
            }
            line += " end=";
            line += end;
            out.push_back(std::move(line));
            break;
        }
        case StepKind::copy: {
            std::string line = " K ";
            detail::add_num(line, ids.id(step.target));
            line += "->";
            detail::add_num(line, ids.id(step.other));
            line += ' ';
            detail::add_num(line, step.copy_w);
            line += 'x';
            detail::add_num(line, step.copy_h);
            line += " why=";
            line += copy_why_name(step.copy_why);
            out.push_back(std::move(line));
            break;
        }
        case StepKind::clear_pass: {
            std::string line = " X ";
            detail::add_num(line, ids.id(step.target));
            out.push_back(std::move(line));
            break;
        }
        case StepKind::clear_depth_pass: {
            std::string line = " Z ";
            detail::add_num(line, ids.id(step.target));
            line += step.depth_clear.depth ? " d" : "";
            line += step.depth_clear.stencil ? " s" : "";
            out.push_back(std::move(line));
            break;
        }
        case StepKind::draw:
        case StepKind::end_pass:
            break;
        }
    }
    return out;
}

}  // namespace nwii::runtime::passtrace
