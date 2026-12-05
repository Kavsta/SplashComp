#pragma once

// cshotspot (2026-12-05) NWIIU_HOSTPC_SAMPLE=<from>-<to> (swap numbers) +
// NWIIU_HOSTPC_SAMPLE_FILE=<path> [+ NWIIU_HOSTPC_SAMPLE_US=<us>, default 200]:
// diagnostic flat profile of host program counters. A profiling timer
// (ITIMER_PROF, CPU time of the process) runs between the two swaps; the
// signal handler records the interrupted host pc and whether it interrupted
// the main thread. At <to> the samples are written as text: a header with the
// image slide, then "<unslid pc hex> <main 0/1> <count> <guest thread>" rows
// (guest thread = the cooperative slice running on the main host thread). Leaf pcs
// only (no stacks); map them with atos. macOS/arm64 and x86-64 only; a no-op
// elsewhere and when the env is unset. Never on in a speed measurement.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <pthread.h>
#include <signal.h>
#include <sys/time.h>
#include <sys/ucontext.h>
#endif

namespace nwii::runtime::hostpc {

// Parses "from-to" (decimal swaps, from < to); false otherwise.
inline bool parse_window(const char* text, uint32_t& from, uint32_t& to) {
    if (text == nullptr || text[0] == '\0') return false;
    char* end = nullptr;
    const unsigned long a = std::strtoul(text, &end, 10);
    if (end == text || *end != '-') return false;
    const char* rest = end + 1;
    const unsigned long b = std::strtoul(rest, &end, 10);
    if (end == rest || *end != '\0' || b <= a || b > 0xFFFFFFFFul) return false;
    from = static_cast<uint32_t>(a);
    to = static_cast<uint32_t>(b);
    return true;
}

// Guest thread whose slice is running on the cooperative host thread (set by
// Executor::run_slice once per slice while sampling is configured; 0 = none).
inline std::atomic<uint32_t>& current_guest_thread() {
    static std::atomic<uint32_t> t{0};
    return t;
}

struct Samples {
    static constexpr size_t kCapacity = size_t{1} << 19;
    std::vector<uint64_t> pcs;     // bit 0 = sampled on the main host thread
    std::vector<uint32_t> threads; // guest thread running at the sample
    std::atomic<size_t> count{0};
    void record(uint64_t pc, bool main_thread, uint32_t guest_thread = 0) {
        const size_t i = count.fetch_add(1, std::memory_order_relaxed);
        if (i < pcs.size()) {
            pcs[i] = (pc & ~uint64_t{1}) | (main_thread ? 1 : 0);
            if (i < threads.size()) threads[i] = guest_thread;
        }
    }
    struct Key {
        uint64_t pc;
        int main_thread;
        uint32_t guest_thread;
        bool operator<(const Key& o) const {
            if (pc != o.pc) return pc < o.pc;
            if (main_thread != o.main_thread) return main_thread < o.main_thread;
            return guest_thread < o.guest_thread;
        }
    };
    // rows keyed by (pc - slide, main flag, guest thread), sorted by pc.
    std::map<Key, uint64_t> histogram(uint64_t slide) const {
        std::map<Key, uint64_t> h;
        const size_t n = std::min(count.load(std::memory_order_relaxed), pcs.size());
        for (size_t i = 0; i < n; ++i)
            ++h[Key{(pcs[i] & ~uint64_t{1}) - slide, static_cast<int>(pcs[i] & 1),
                    i < threads.size() ? threads[i] : 0}];
        return h;
    }
};
inline Samples& samples() {
    static Samples s;
    return s;
}

#if defined(__APPLE__)
inline void on_signal(int, siginfo_t*, void* context) {
    const auto* uc = static_cast<const ucontext_t*>(context);
#if defined(__arm64__) || defined(__aarch64__)
    const uint64_t pc = __darwin_arm_thread_state64_get_pc(uc->uc_mcontext->__ss);
#else
    const uint64_t pc = uc->uc_mcontext->__ss.__rip;
#endif
    const bool main_thread = pthread_main_np() != 0;
    samples().record(pc, main_thread,
                     main_thread ? current_guest_thread().load(std::memory_order_relaxed) : 0);
}
#endif

inline bool configured() {
    static const bool v = std::getenv("NWIIU_HOSTPC_SAMPLE") != nullptr &&
                          std::getenv("NWIIU_HOSTPC_SAMPLE_FILE") != nullptr;
    return v;
}

// Call once per swap from the thread that presents.
inline void on_swap(uint32_t swap) {
#if defined(__APPLE__)
    static const struct Config {
        bool on = false;
        uint32_t from = 0, to = 0, us = 200;
        const char* file = nullptr;
        Config() {
            file = std::getenv("NWIIU_HOSTPC_SAMPLE_FILE");
            on = file != nullptr && parse_window(std::getenv("NWIIU_HOSTPC_SAMPLE"), from, to);
            if (const char* e = std::getenv("NWIIU_HOSTPC_SAMPLE_US")) {
                const long v = std::strtol(e, nullptr, 10);
                if (v >= 50 && v <= 100000) us = static_cast<uint32_t>(v);
            }
        }
    } config;
    if (!config.on) return;
    static int state = 0;  // 0 before, 1 sampling, 2 done
    if (state == 0 && swap >= config.from && swap < config.to) {
        state = 1;
        samples().pcs.assign(Samples::kCapacity, 0);
        samples().threads.assign(Samples::kCapacity, 0);
        struct sigaction action {};
        action.sa_sigaction = &on_signal;
        action.sa_flags = SA_SIGINFO | SA_RESTART;
        sigemptyset(&action.sa_mask);
        sigaction(SIGPROF, &action, nullptr);
        itimerval timer{};
        timer.it_interval.tv_usec = static_cast<int>(config.us);
        timer.it_value.tv_usec = static_cast<int>(config.us);
        setitimer(ITIMER_PROF, &timer, nullptr);
        std::fprintf(stderr, "HOSTPC-SAMPLE start swap=%u us=%u\n", swap, config.us);
    } else if (state == 1 && swap >= config.to) {
        state = 2;
        itimerval timer{};
        setitimer(ITIMER_PROF, &timer, nullptr);
        signal(SIGPROF, SIG_IGN);
        const uint64_t slide = static_cast<uint64_t>(_dyld_get_image_vmaddr_slide(0));
        const auto h = samples().histogram(slide);
        if (std::FILE* f = std::fopen(config.file, "w")) {
            std::fprintf(f, "# hostpc slide=%llx samples=%zu from=%u to=%u us=%u\n",
                         static_cast<unsigned long long>(slide),
                         samples().count.load(), config.from, swap, config.us);
            for (const auto& [key, n] : h)
                std::fprintf(f, "%llx %d %llu %08X\n", static_cast<unsigned long long>(key.pc),
                             key.main_thread, static_cast<unsigned long long>(n), key.guest_thread);
            std::fclose(f);
        }
        std::fprintf(stderr, "HOSTPC-SAMPLE end swap=%u samples=%zu\n", swap, samples().count.load());
    }
#else
    static_cast<void>(swap);
#endif
}

}  // namespace nwii::runtime::hostpc
