#pragma once

// hitch2 NWIIU_DL_SLOW=<ms> (diagnostic, default off): per display-list replay
// (GX2CallDisplayList / GX2DirectCallDisplayList) whose wall time is at least
// <ms>, one line that splits the call into its phases and says whether the
// thread computed or was blocked / descheduled:
//   DL-SLOW swap= list= cmds= wall= cpu= pre= wr= maxcmd=<name>:<idx>:<ms>
//           top=<name>:<idx>:<ms>:<cpu ms>,..
// wall = whole call, cpu = this thread's CPU time over the same span (wall >>
// cpu = blocked or descheduled), pre = list reservation + render-thread
// barrier before the first command, wr = payload / stack writes into guest
// memory, top = the three slowest commands (wall, thread cpu).
// The pure part (threshold parse, top-N, line format) is unit-tested.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace nwii::runtime::dlslow {

// -1 = off. "0" is valid (every replay), non-numbers = off.
inline double parse_threshold_ms(const char* text) {
    if (text == nullptr || *text == '\0') return -1.0;
    char* end = nullptr;
    const double v = std::strtod(text, &end);
    if (end == text || v < 0.0) return -1.0;
    return v;
}

struct Top {
    uint64_t wall_ns{};
    uint64_t cpu_ns{};
    uint32_t index{};
    uint32_t command{};
};

struct TopN {
    static constexpr int kN = 3;
    Top top[kN]{};
    void add(const Top& t) {
        int slot = -1;
        for (int i = 0; i < kN; ++i) {
            if (t.wall_ns > top[i].wall_ns) { slot = i; break; }
        }
        if (slot < 0) return;
        for (int i = kN - 1; i > slot; --i) top[i] = top[i - 1];
        top[slot] = t;
    }
};

struct Line {
    uint64_t swap{};
    uint32_t list{};
    uint32_t cmds{};
    uint64_t wall_ns{}, cpu_ns{}, pre_ns{}, write_ns{};
};

// names[command - 1] is the handler name of a recorded command id.
template <typename Names>
std::string format(const Line& l, const TopN& t, const Names& names) {
    char head[256];
    std::snprintf(head, sizeof head,
                  "DL-SLOW swap=%llu list=%08X cmds=%u wall=%.3f cpu=%.3f "
                  "pre=%.3f wr=%.3f",
                  static_cast<unsigned long long>(l.swap), l.list, l.cmds,
                  l.wall_ns / 1e6, l.cpu_ns / 1e6, l.pre_ns / 1e6,
                  l.write_ns / 1e6);
    std::string out = head;
    const auto name_of = [&](uint32_t command) -> std::string {
        return command >= 1 && command - 1 < names.size()
                   ? std::string(names[command - 1]) : std::string("?");
    };
    out += " maxcmd=";
    if (t.top[0].wall_ns == 0) {
        out += "none";
    } else {
        char one[160];
        std::snprintf(one, sizeof one, "%s:%u:%.3f",
                      name_of(t.top[0].command).c_str(), t.top[0].index,
                      t.top[0].wall_ns / 1e6);
        out += one;
    }
    out += " top=";
    bool first = true;
    for (const auto& e : t.top) {
        if (e.wall_ns == 0) break;
        char one[160];
        std::snprintf(one, sizeof one, "%s%s:%u:%.3f:%.3f", first ? "" : ",",
                      name_of(e.command).c_str(), e.index, e.wall_ns / 1e6,
                      e.cpu_ns / 1e6);
        out += one;
        first = false;
    }
    return out;
}

}  // namespace nwii::runtime::dlslow
