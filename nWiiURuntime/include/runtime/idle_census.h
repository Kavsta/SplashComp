#pragma once

// csperf NWIIU_IDLE_WAIT_CENSUS=1 (diagnostic, default off): where does the
// host sleep when every guest thread waits? Each idle jump's wall time is
// charged to the earliest sleeper (kind 's', site = its saved lr, i.e. the
// caller of OSSleepTicks & co.) and to every thread blocked on a wait object
// (kind 'b', site = the object). Machine prints an IDLE-WAIT line every ~2 s.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace nwii::runtime::idlecensus {

inline bool enabled(const char* text) {
    return text != nullptr && text[0] == '1' && text[1] == '\0';
}

class Census {
public:
    void add(char kind, uint32_t thread, uint32_t site, uint64_t ns) {
        auto& e = rows_[{kind, thread, site}];
        e.first += ns;
        ++e.second;
    }
    void jump(uint64_t ns) {
        total_ns_ += ns;
        ++jumps_;
    }
    uint64_t total_ns() const { return total_ns_; }
    uint64_t jumps() const { return jumps_; }
    // "IDLE-WAIT total_ms=12.3 jumps=40 s:THREAD@SITE=ms/n ... b:THREAD@OBJ=ms/n ..."
    std::string report(size_t top) const {
        std::vector<std::pair<std::tuple<char, uint32_t, uint32_t>, std::pair<uint64_t, uint32_t>>> v(
            rows_.begin(), rows_.end());
        std::stable_sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
            return a.second.first > b.second.first;
        });
        char buf[96];
        std::snprintf(buf, sizeof buf, "IDLE-WAIT total_ms=%.1f jumps=%llu",
                      static_cast<double>(total_ns_) / 1e6, static_cast<unsigned long long>(jumps_));
        std::string out = buf;
        for (size_t i = 0; i < v.size() && i < top; ++i) {
            const auto& [k, e] = v[i];
            std::snprintf(buf, sizeof buf, " %c:%08X@%08X=%.1f/%u", std::get<0>(k), std::get<1>(k),
                          std::get<2>(k), static_cast<double>(e.first) / 1e6, e.second);
            out += buf;
        }
        return out;
    }
    void clear() {
        rows_.clear();
        total_ns_ = 0;
        jumps_ = 0;
    }

private:
    std::map<std::tuple<char, uint32_t, uint32_t>, std::pair<uint64_t, uint32_t>> rows_;
    uint64_t total_ns_{};
    uint64_t jumps_{};
};

}  // namespace nwii::runtime::idlecensus
