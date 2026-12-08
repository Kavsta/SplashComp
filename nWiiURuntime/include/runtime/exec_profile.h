#pragma once

// wwhd2 NWIIU_EXEC_PROFILE=<file> (diagnostic, default off): count every guest
// PC the executor dispatches (interpreter steps and native dispatch entries)
// and write "PC COUNT" lines (hex PC, decimal count, ascending PC) to <file>
// every few seconds and at exit. Feeds `nwiiu-recompile --only-functions`, so
// a title can be built with native code for the functions it actually runs
// (a fraction of the multi-GB full build) and the interpreter for the rest.
// Counters live in 64 KiB-address pages allocated on first touch. Single
// writer: the executor runs guest code on one host thread at a time.

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

namespace nwii::runtime::execprofile {

class ExecProfile {
public:
    static constexpr uint32_t kPageWords = 0x4000;  // 64 KiB of guest code per page

    void hit(uint32_t pc) {
        auto& page = pages_[pc >> 16];
        if (!page) {
            page = std::make_unique<std::array<uint32_t, kPageWords>>();
            page->fill(0);
        }
        uint32_t& count = (*page)[(pc & 0xFFFFu) >> 2];
        if (count != UINT32_MAX) ++count;
        ++hits_;
    }
    uint32_t count(uint32_t pc) const {
        const auto& page = pages_[pc >> 16];
        return page ? (*page)[(pc & 0xFFFFu) >> 2] : 0u;
    }
    uint64_t hits() const { return hits_; }

    // Ascending (pc, count) of every PC with a non-zero count.
    std::vector<std::pair<uint32_t, uint32_t>> entries() const {
        std::vector<std::pair<uint32_t, uint32_t>> out;
        for (uint32_t p = 0; p < pages_.size(); ++p) {
            if (!pages_[p]) continue;
            for (uint32_t w = 0; w < kPageWords; ++w) {
                if (const uint32_t c = (*pages_[p])[w]; c != 0) {
                    out.emplace_back((p << 16) | (w << 2), c);
                }
            }
        }
        return out;
    }

    // Writes <path> through <path>.tmp + rename (a reader never sees half a file).
    bool write(const std::filesystem::path& path) const {
        const auto tmp = std::filesystem::path(path.string() + ".tmp");
        {
            std::ofstream out(tmp, std::ios::trunc);
            if (!out) return false;
            char line[32];
            for (const auto& [pc, c] : entries()) {
                std::snprintf(line, sizeof(line), "%08X %u\n", pc, c);
                out << line;
            }
            if (!out) return false;
        }
        std::error_code ec;
        std::filesystem::rename(tmp, path, ec);
        return !ec;
    }

    // Called on every hit when the gate is on: writes at most every `period`.
    void maybe_write(const std::filesystem::path& path,
                     std::chrono::steady_clock::duration period = std::chrono::seconds(5)) {
        if ((hits_ & 0xFFFFFu) != 0) return;  // look at the clock every ~1M hits
        const auto now = std::chrono::steady_clock::now();
        if (now - last_write_ < period) return;
        last_write_ = now;
        write(path);
    }

private:
    std::array<std::unique_ptr<std::array<uint32_t, kPageWords>>, 0x10000> pages_{};
    uint64_t hits_{};
    std::chrono::steady_clock::time_point last_write_{};
};

// The process-wide profile of NWIIU_EXEC_PROFILE (nullptr when the gate is off);
// written once more when the process exits normally.
inline ExecProfile* global() {
    struct Holder {
        std::string path;
        std::unique_ptr<ExecProfile> profile;
        Holder() {
            if (const char* p = std::getenv("NWIIU_EXEC_PROFILE"); p != nullptr && p[0] != '\0') {
                path = p;
                profile = std::make_unique<ExecProfile>();
            }
        }
        ~Holder() {
            if (profile) profile->write(path);
        }
    };
    static Holder holder;
    return holder.profile.get();
}
inline const std::string& global_path() {
    static const std::string path = [] {
        const char* p = std::getenv("NWIIU_EXEC_PROFILE");
        return std::string(p != nullptr ? p : "");
    }();
    return path;
}

}  // namespace nwii::runtime::execprofile
