#include "runtime/native_hooks.h"
#include "runtime/env_cache.h"
#include "runtime/lz.h"
#include "runtime/patch_bypass.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <cstring>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace nwii::runtime {
namespace {
// Yaz0/SZS, decoded one byte at a time by the guest: interpreting it costs
// billions of guest instructions per boot. This mirrors the guest semantics
// exactly — r3 = destination, r4 = stream with the decoded size at +0x04 and
// the payload at +0x10, returns the decoded size in r3. When a back-reference
// would overrun the remaining output budget the guest exits without copying it;
// so do we.
void yaz0_decode(CPUContext& cpu, GuestMemory& memory) {
    if (NWII_CACHED_GETENV("NWIIU_YAZ0_TRACE") != nullptr) {
        std::fprintf(stderr, "YAZ0-HLE dst=%08X src=%08X\n", cpu.gpr[3],
                     cpu.gpr[4]);
    }
    const uint32_t pc = cpu.pc;
    uint32_t dst = cpu.gpr[3];
    uint32_t src = cpu.gpr[4];
    const uint32_t size = memory.read32(src + 4, pc);
    src += 0x10;
    int64_t remaining = size;
    uint32_t flags = 0;
    uint32_t flag_bits = 0;
    while (remaining > 0) {
        if (flag_bits == 0) {
            flags = memory.read8(src++, pc);
            flag_bits = 8;
        }
        if ((flags & 0x80u) != 0) {
            memory.write8(dst++, memory.read8(src++, pc), pc);
            --remaining;
        } else {
            const uint32_t first = memory.read8(src++, pc);
            const uint32_t second = memory.read8(src++, pc);
            const uint32_t distance = (((first & 0x0Fu) << 8) | second) + 1;
            uint32_t length = first >> 4;
            if (length == 0) {
                length = memory.read8(src++, pc) + 0x10u;
            }
            length += 2;
            remaining -= length;
            if (remaining < 0) {
                break;
            }
            for (uint32_t index = 0; index < length; ++index, ++dst) {
                memory.write8(dst, memory.read8(dst - distance, pc), pc);
            }
        }
        flags <<= 1;
        --flag_bits;
    }
    cpu.gpr[3] = size;
    cpu.instruction_count += 32 + size / 8;
    cpu.pc = cpu.lr;
}


// ---- LZ11 token loop (NWIIU_HLE_LZ11=1|verify) -----------------------------
// Replaces an inlined Nintendo LZ11 decode loop (flag byte MSB first, 1 =
// back-reference; length forms 0x11+ / 0x111+ / hi+1, 12-bit distance). The
// guest loop copies one byte per block dispatch, which made it the top
// main-thread cost of Color Splash scene loads. Parameters name the guest
// registers: src (stream start), skip (header bytes before the tokens), cur
// (register the guest advances through the stream), dst, len (bytes to
// produce, counted down to 0), and exit (guest address after the loop).
// On exit the hook leaves cur = end of consumed stream, dst = dst + len,
// len = 0, exactly what the guest loop leaves in those registers. It never
// writes guest memory outside [dst, dst+len).
//
// The hook declines (runs the guest loop instead) when an in-place stream
// would be overwritten before it is read, the source ends early, or a
// reference reaches before readable memory.
//
// verify: the native result is computed but not written; the guest loop
// runs, and a checkpoint patch at `exit` compares output bytes, the three
// registers and a 64-byte guard band after the output. Mismatches are logged.
struct Lz11Params {
    uint32_t src = 4, skip = 0, cur = 4, dst = 3, len = 5, exit = 0;
    int mode = 0;  // NWIIU_HLE_LZ11 at registration: 1 = native, 2 = verify
};


struct Lz11Counters {
    std::atomic<uint64_t> calls{}, native{}, declined{}, verified{},
        mismatches{}, bytes{};
};
Lz11Counters g_lz11;

constexpr uint32_t kLz11Guard = 64;
constexpr size_t kLz11History = 0x1000;

struct Lz11Pending {
    uint32_t dst = 0, len = 0, src_end = 0;
    std::vector<uint8_t> expected;
    std::vector<uint8_t> guard;  // bytes after the output before the guest ran
};
struct Lz11Job;
struct HookState {
    std::mutex mutex;
    std::map<uint32_t, Lz11Params> params;
    std::map<uint32_t, uint32_t> exit_of;
    std::map<uint64_t, Lz11Pending> pending;
    std::map<uint64_t, std::shared_ptr<Lz11Job>> jobs;
};
std::mutex g_hook_states_mutex;
std::map<GuestMemory*, std::weak_ptr<HookState>> g_hook_states;

std::shared_ptr<HookState> hook_state_for(GuestMemory& memory) {
    std::lock_guard lock(g_hook_states_mutex);
    const auto it = g_hook_states.find(&memory);
    if (it == g_hook_states.end()) throw std::runtime_error("native hook has no owning session");
    auto state = it->second.lock();
    if (!state) throw std::runtime_error("native hook session has expired");
    return state;
}

int lz11_mode() {
    // Read at hook registration (not a hot path), uncached so tests can vary it.
    const char* raw = std::getenv("NWIIU_HLE_LZ11");
    if (raw == nullptr || raw[0] == '\0' || std::strcmp(raw, "0") == 0) {
        return 0;
    }
    return std::strcmp(raw, "verify") == 0 ? 2 : 1;
}

Lz11Params lz11_params_at(HookState& state, uint32_t address) {
    std::lock_guard lock(state.mutex);
    const auto found = state.params.find(address);
    if (found == state.params.end()) {
        throw std::runtime_error("Lz11Loop: no parameters for hook address");
    }
    return found->second;
}

void lz11_log_summary(const char* why) {
    std::fprintf(stderr,
                 "LZ11-HLE %s calls=%llu native=%llu declined=%llu "
                 "verified=%llu mismatches=%llu bytes=%llu\n",
                 why, static_cast<unsigned long long>(g_lz11.calls.load()),
                 static_cast<unsigned long long>(g_lz11.native.load()),
                 static_cast<unsigned long long>(g_lz11.declined.load()),
                 static_cast<unsigned long long>(g_lz11.verified.load()),
                 static_cast<unsigned long long>(g_lz11.mismatches.load()),
                 static_cast<unsigned long long>(g_lz11.bytes.load()));
}

// Reads up to `size` guest bytes at `address`, stopping at the first
// unreadable page. Returns the number of bytes read.
size_t lz11_read_prefix(GuestMemory& memory, uint32_t address, size_t size,
                        uint8_t* out, uint32_t pc) {
    size_t done = 0;
    while (done < size) {
        const uint32_t at = address + static_cast<uint32_t>(done);
        const size_t page_left = 0x1000 - (at & 0xFFFu);
        const size_t chunk = std::min(size - done, page_left);
        try {
            memory.read_bytes(at, std::span<uint8_t>(out + done, chunk), pc);
        } catch (const GuestFault&) {
            break;
        }
        done += chunk;
    }
    return done;
}

void lz11_decline(CPUContext& cpu, const char* why, uint32_t dst, uint32_t len) {
    const uint64_t n = g_lz11.declined.fetch_add(1) + 1;
    if (n <= 8 || (n & (n - 1)) == 0) {
        std::fprintf(stderr, "LZ11-HLE declined #%llu (%s) at=%08X dst=%08X len=%u\n",
                     static_cast<unsigned long long>(n), why, cpu.pc, dst, len);
    }
    request_patch_bypass(cpu, cpu.pc);  // run the guest loop this time
}

// One decode of [src, ...) into a host buffer laid out as
// [history | len output bytes]. Reads guest memory only (no writes), so it can
// run on a worker thread while the guest thread waits.
struct Lz11Decode {
    std::vector<uint8_t> buffer;  // history_want bytes of history, then the output
    size_t history_want = 0;
    lz::Lz11BodyResult result;
    double ms = 0;
    const uint8_t* out() const { return buffer.data() + history_want; }
};

void lz11_decode(GuestMemory& memory, uint32_t src, uint32_t dst, uint32_t len,
                 uint32_t pc, Lz11Decode& d) {
    const auto start = std::chrono::steady_clock::now();
    // Worst case a stream spends 9 source bytes per 8 output bytes (literal
    // groups) plus a partial group; read that much where it is readable.
    const size_t src_bound = size_t{len} + len / 8 + 16;
    d.history_want = std::min<size_t>(kLz11History, dst);
    std::vector<uint8_t> source(src_bound);
    d.buffer.resize(d.history_want + len);
    const size_t src_avail = lz11_read_prefix(memory, src, src_bound, source.data(), pc);
    // History: the readable bytes right before dst (a back-reference may
    // reach them, as the guest's would). Whole window, else dst's own page.
    size_t history = 0;
    for (const size_t want :
         {d.history_want, std::min<size_t>(d.history_want, dst & 0xFFFu)}) {
        if (want != 0 &&
            lz11_read_prefix(memory, dst - static_cast<uint32_t>(want), want,
                             d.buffer.data() + (d.history_want - want), pc) == want) {
            history = want;
            break;
        }
    }
    // In-place streams (the stream inside the output buffer, as the loader
    // lays out large resources) are exact as long as the output never
    // overwrites a stream byte before the guest would read it; the decoder
    // checks every read against the bytes written so far.
    d.result = lz::lz11_decode_body(
        std::span<const uint8_t>(source.data(), src_avail),
        d.buffer.data() + d.history_want, len, history,
        int64_t{src} - int64_t{dst});
    d.ms = std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now() - start).count();
}

// Large decodes run on a worker thread. The guest thread stays at the hook
// and yields its slice (cooperative scheduling keeps running the other guest
// threads) until the worker is done; then the output is written in bounded
// chunks, one chunk per dispatch, so no single slice stalls the frame. A
// one-shot decode of a 56 MB resource made a 100 ms frame (A/B 2026-11-30).
struct Lz11Job {
    uint32_t src = 0, dst = 0, len = 0;
    std::atomic<bool> done{false};
    Lz11Decode decode;
    uint32_t written = 0;
    std::thread worker;
    ~Lz11Job() { if (worker.joinable()) worker.join(); }
};

size_t lz11_async_min() {
    const char* raw = std::getenv("NWIIU_HLE_LZ11_ASYNC_MIN");  // once per decode
    return raw == nullptr ? size_t{256} << 10 : std::strtoull(raw, nullptr, 0);
}
size_t lz11_write_chunk() {
    const char* raw = std::getenv("NWIIU_HLE_LZ11_CHUNK");
    const size_t v = raw == nullptr ? size_t{2} << 20 : std::strtoull(raw, nullptr, 0);
    return v == 0 ? size_t{2} << 20 : v;
}

void lz11_yield(CPUContext& cpu) {
    // End this slice without moving the guest: the scheduler runs the other
    // guest threads and comes back to the hook later.
    if (cpu.instruction_count < cpu.native_instruction_endpoint) {
        cpu.instruction_count = cpu.native_instruction_endpoint;
    }
}

void lz11_finish(CPUContext& cpu, const Lz11Params& p, uint32_t src, uint32_t dst,
                 uint32_t len, size_t consumed) {
    cpu.gpr[p.cur] = src + static_cast<uint32_t>(consumed);
    cpu.gpr[p.dst] = dst + len;
    cpu.gpr[p.len] = 0;
    cpu.instruction_count += 32 + len / 8;
    cpu.pc = p.exit;
    const uint64_t n = g_lz11.native.fetch_add(1) + 1;
    g_lz11.bytes.fetch_add(len);
    if ((n & 0xFF) == 0) {
        lz11_log_summary("summary");
    }
}

void lz11_loop(CPUContext& cpu, GuestMemory& memory) {
    const uint32_t hook = cpu.pc;
    const auto state = hook_state_for(memory);
    const Lz11Params p = lz11_params_at(*state, hook);
    const int mode = p.mode;
    const uint32_t src = cpu.gpr[p.src] + p.skip;
    const uint32_t dst = cpu.gpr[p.dst];
    const uint32_t len = cpu.gpr[p.len];
    const uint64_t key = (uint64_t{cpu.gpr[1]} << 32) | hook;

    if (mode == 1) {  // a running job for this guest thread?
        std::shared_ptr<Lz11Job> job;
        {
            std::lock_guard lock(state->mutex);
            const auto found = state->jobs.find(key);
            if (found != state->jobs.end()) {
                job = found->second;
            }
        }
        if (NWII_CACHED_GETENV("NWIIU_HLE_LZ11_TRACE") != nullptr) {
            std::fprintf(stderr, "LZ11-TRACE enter key=%016llX job=%d done=%d written=%u\n",
                         static_cast<unsigned long long>(key), job != nullptr ? 1 : 0,
                         job != nullptr && job->done.load() ? 1 : 0,
                         job != nullptr ? job->written : 0u);
        }
        if (job != nullptr && job->src == src && job->dst == dst && job->len == len) {
            if (!job->done.load(std::memory_order_acquire)) {
                lz11_yield(cpu);
                return;
            }
            const auto& r = job->decode.result;
            if (!r.ok) {
                std::lock_guard lock(state->mutex);
                state->jobs.erase(key);
            }
            if (!r.ok) {
                lz11_decline(cpu,
                             r.hazard ? "in-place stream overtaken by its output"
                                      : "short source or reference before memory",
                             dst, len);
                return;
            }
            const uint32_t chunk = static_cast<uint32_t>(
                std::min<size_t>(lz11_write_chunk(), len - job->written));
            memory.write_bytes(dst + job->written,
                               std::span<const uint8_t>(job->decode.out() + job->written, chunk),
                               hook);
            job->written += chunk;
            if (job->written < len) {
                lz11_yield(cpu);
                return;
            }
            {
                std::lock_guard lock(state->mutex);
                state->jobs.erase(key);
            }
            lz11_finish(cpu, p, src, dst, len, r.consumed);
            return;
        }
    }

    const uint64_t call = g_lz11.calls.fetch_add(1) + 1;
    if (call <= 4) {
        uint8_t head[8]{};
        const size_t got = lz11_read_prefix(memory, cpu.gpr[p.src], 8, head, hook);
        std::fprintf(stderr,
                     "LZ11-HLE call=%llu mode=%s at=%08X src=%08X dst=%08X len=%u "
                     "header[%zu]=%02X %02X %02X %02X %02X %02X %02X %02X\n",
                     static_cast<unsigned long long>(call),
                     mode == 2 ? "verify" : "1", hook, cpu.gpr[p.src], dst, len,
                     got, head[0], head[1], head[2], head[3], head[4], head[5],
                     head[6], head[7]);
    }

    if (mode == 1 && len >= lz11_async_min()) {
        auto job = std::make_shared<Lz11Job>();
        job->src = src;
        job->dst = dst;
        job->len = len;
        {
            std::lock_guard lock(state->mutex);
            state->jobs[key] = job;
        }
        GuestMemory* mem = &memory;
        // The owning session keeps the job and joins it at teardown. Capture a
        // raw job pointer so the worker cannot become the last owner and join
        // itself when it finishes.
        job->worker = std::thread([work = job.get(), mem, hook] {
            auto* job = work;
            try {
                lz11_decode(*mem, job->src, job->dst, job->len, hook, job->decode);
            } catch (...) {
                // Do not terminate the process on a worker exception. A failed
                // native decode falls back to the checked guest path.
                job->decode.result = {};
            }
            if (job->len >= (1u << 20)) {
                std::fprintf(stderr, "LZ11-HLE async dst=%08X len=%u decode_ms=%.1f ok=%d\n",
                             job->dst, job->len, job->decode.ms,
                             job->decode.result.ok ? 1 : 0);
            }
            job->done.store(true, std::memory_order_release);
        });
        lz11_yield(cpu);
        return;
    }

    Lz11Decode d;
    lz11_decode(memory, src, dst, len, hook, d);
    const lz::Lz11BodyResult& result = d.result;
    if (!result.ok) {
        lz11_decline(cpu,
                     result.hazard ? "in-place stream overtaken by its output"
                                   : "short source or reference before memory",
                     dst, len);
        return;
    }
    const uint32_t src_end = src + static_cast<uint32_t>(result.consumed);
    if (mode == 2) {
        Lz11Pending pending;
        pending.dst = dst;
        pending.len = len;
        pending.src_end = src_end;
        pending.expected.assign(d.out(), d.out() + len);
        pending.guard.resize(kLz11Guard);
        pending.guard.resize(lz11_read_prefix(memory, dst + len, kLz11Guard,
                                              pending.guard.data(), hook));
        {
            std::lock_guard lock(state->mutex);
            state->pending[(uint64_t{cpu.gpr[1]} << 32) | p.exit] =
                std::move(pending);
        }
        request_patch_bypass(cpu, hook);  // now run the guest loop
        return;
    }
    if (len != 0) {
        memory.write_bytes(dst, std::span<const uint8_t>(d.out(), len), hook);
    }
    lz11_finish(cpu, p, src, dst, len, result.consumed);
}

// verify checkpoint at the loop exit: compare, then run the guest exit code.
void lz11_exit_check(CPUContext& cpu, GuestMemory& memory) {
    const uint32_t exit = cpu.pc;
    const auto state = hook_state_for(memory);
    uint32_t hook = 0;
    {
        std::lock_guard lock(state->mutex);
        const auto found = state->exit_of.find(exit);
        hook = found == state->exit_of.end() ? 0 : found->second;
    }
    Lz11Pending pending;
    bool have = false;
    {
        std::lock_guard lock(state->mutex);
        const auto found =
            state->pending.find((uint64_t{cpu.gpr[1]} << 32) | exit);
        if (found != state->pending.end()) {
            pending = std::move(found->second);
            state->pending.erase(found);
            have = true;
        }
    }
    if (have && hook != 0) {
        const Lz11Params p = lz11_params_at(*state, hook);
        std::vector<uint8_t> actual(pending.len);
        const size_t got =
            lz11_read_prefix(memory, pending.dst, pending.len, actual.data(), exit);
        size_t first = pending.len, diffs = 0;
        for (size_t i = 0; i < got; ++i) {
            if (actual[i] != pending.expected[i]) {
                diffs++;
                first = std::min(first, i);
            }
        }
        if (got < pending.len) {
            diffs += pending.len - got;
            first = std::min(first, got);
        }
        std::vector<uint8_t> guard(pending.guard.size());
        lz11_read_prefix(memory, pending.dst + pending.len,
                         static_cast<uint32_t>(guard.size()), guard.data(), exit);
        const bool guard_ok = guard == pending.guard;
        const bool regs_ok = cpu.gpr[p.cur] == pending.src_end &&
                             cpu.gpr[p.dst] == pending.dst + pending.len &&
                             cpu.gpr[p.len] == 0;
        g_lz11.verified.fetch_add(1);
        g_lz11.bytes.fetch_add(pending.len);
        if (diffs != 0 || !guard_ok || !regs_ok) {
            const uint64_t n = g_lz11.mismatches.fetch_add(1) + 1;
            if (n <= 32) {
                std::fprintf(stderr,
                             "LZ11-VERIFY mismatch #%llu dst=%08X len=%u diffs=%zu "
                             "first=%zu guard=%s cur=%08X/%08X dst_end=%08X/%08X "
                             "len_reg=%u\n",
                             static_cast<unsigned long long>(n), pending.dst,
                             pending.len, diffs, first, guard_ok ? "ok" : "CHANGED",
                             cpu.gpr[p.cur], pending.src_end, cpu.gpr[p.dst],
                             pending.dst + pending.len, cpu.gpr[p.len]);
            }
        }
        const uint64_t v = g_lz11.verified.load();
        if (v <= 4 || (v & 0xFF) == 0) {
            lz11_log_summary("verify");
        }
    }
    request_patch_bypass(cpu, exit);
}

uint32_t parse_register(std::string_view value, std::string_view spec) {
    if (value.size() < 2 || value[0] != 'r') {
        throw std::runtime_error("HLE hook '" + std::string(spec) +
                                 "': register must be r0..r31");
    }
    const unsigned long n = std::strtoul(std::string(value.substr(1)).c_str(), nullptr, 10);
    if (n > 31) {
        throw std::runtime_error("HLE hook '" + std::string(spec) +
                                 "': register must be r0..r31");
    }
    return static_cast<uint32_t>(n);
}

// "Name(k=v,...)" -> name and key/value pairs.
std::string_view hook_base_name(std::string_view spec) {
    const size_t open = spec.find('(');
    return open == std::string_view::npos ? spec : spec.substr(0, open);
}

std::map<std::string, std::string> hook_params(std::string_view spec) {
    std::map<std::string, std::string> params;
    const size_t open = spec.find('(');
    if (open == std::string_view::npos) {
        return params;
    }
    if (spec.back() != ')') {
        throw std::runtime_error("HLE hook '" + std::string(spec) +
                                 "': missing ')'");
    }
    std::string_view body = spec.substr(open + 1, spec.size() - open - 2);
    while (!body.empty()) {
        const size_t comma = body.find(',');
        const std::string_view item = body.substr(0, comma);
        const size_t eq = item.find('=');
        if (eq == std::string_view::npos || eq == 0) {
            throw std::runtime_error("HLE hook '" + std::string(spec) +
                                     "': parameter needs key=value");
        }
        params[std::string(item.substr(0, eq))] = std::string(item.substr(eq + 1));
        body = comma == std::string_view::npos ? std::string_view{}
                                               : body.substr(comma + 1);
    }
    return params;
}

Lz11Params parse_lz11_params(std::string_view spec) {
    auto params = hook_params(spec);
    Lz11Params p;
    const auto take = [&](const char* key) -> std::string {
        const auto found = params.find(key);
        if (found == params.end()) {
            throw std::runtime_error("HLE hook '" + std::string(spec) +
                                     "': missing parameter " + key);
        }
        std::string value = found->second;
        params.erase(found);
        return value;
    };
    p.src = parse_register(take("src"), spec);
    p.cur = parse_register(take("cur"), spec);
    p.dst = parse_register(take("dst"), spec);
    p.len = parse_register(take("len"), spec);
    p.skip = static_cast<uint32_t>(std::strtoul(take("skip").c_str(), nullptr, 0));
    p.exit = static_cast<uint32_t>(std::strtoul(take("exit").c_str(), nullptr, 16));
    if (!params.empty()) {
        throw std::runtime_error("HLE hook '" + std::string(spec) +
                                 "': unknown parameter " + params.begin()->first);
    }
    if (p.exit == 0 || (p.exit & 3) != 0) {
        throw std::runtime_error("HLE hook '" + std::string(spec) +
                                 "': exit must be a word-aligned address");
    }
    return p;
}

struct NamedHook {
    std::string_view name;
    NativeThunk thunk;
};

// Sorted by name so native_hook_names() can hand out a view of it directly.
constexpr std::array<NamedHook, 2> kNativeHooks{{
    {"Lz11Loop", &lz11_loop},
    {"Yaz0Decode", &yaz0_decode},
}};
} // namespace

NativeThunk find_native_hook(std::string_view name) {
    name = hook_base_name(name);
    const auto found = std::find_if(
        kNativeHooks.begin(), kNativeHooks.end(),
        [name](const NamedHook& hook) { return hook.name == name; });
    return found == kNativeHooks.end() ? nullptr : found->thunk;
}

std::span<const std::string_view> native_hook_names() {
    static const std::array<std::string_view, kNativeHooks.size()> names = [] {
        std::array<std::string_view, kNativeHooks.size()> result{};
        for (size_t index = 0; index < kNativeHooks.size(); ++index) {
            result[index] = kNativeHooks[index].name;
        }
        return result;
    }();
    return names;
}

struct NativeHookSession::Impl {
    GuestMemory& memory;
    std::shared_ptr<HookState> state = std::make_shared<HookState>();
    explicit Impl(GuestMemory& m) : memory(m) {}
};

NativeHookSession::NativeHookSession(GuestMemory& memory)
    : impl_(std::make_unique<Impl>(memory)) {
    std::lock_guard lock(g_hook_states_mutex);
    if (const auto it = g_hook_states.find(&memory);
        it != g_hook_states.end() && !it->second.expired()) {
        throw std::runtime_error("guest memory already has a native hook session");
    }
    g_hook_states[&memory] = impl_->state;
}

NativeHookSession::~NativeHookSession() {
    {
        std::lock_guard lock(g_hook_states_mutex);
        g_hook_states.erase(&impl_->memory);
    }
    // Machine workers have stopped before member destruction. Destroying jobs
    // joins all native workers while guest memory is still alive.
    impl_->state->jobs.clear();
    impl_->state->pending.clear();
}

size_t NativeHookSession::pending_jobs() const {
    std::lock_guard lock(impl_->state->mutex);
    return impl_->state->jobs.size();
}

std::vector<std::pair<uint32_t, NativeThunk>> NativeHookSession::patches(
    uint32_t address, std::string_view spec) {
    const auto& state = impl_->state;
    const NativeThunk thunk = find_native_hook(spec);
    if (thunk == nullptr) {
        throw std::runtime_error("unknown HLE hook '" + std::string(spec) + "'");
    }
    std::vector<std::pair<uint32_t, NativeThunk>> patches;
    if (thunk == &lz11_loop) {
        Lz11Params p = parse_lz11_params(spec);  // validate even when off
        const int mode = lz11_mode();
        p.mode = mode;
        if (mode == 0) {
            return patches;
        }
        {
            std::lock_guard lock(state->mutex);
            state->params[address] = p;
            state->exit_of[p.exit] = address;
        }
        patches.emplace_back(address, thunk);
        if (mode == 2) {
            patches.emplace_back(p.exit, &lz11_exit_check);
        }
        std::fprintf(stderr, "LZ11-HLE mode=%s at=%08X exit=%08X\n",
                     mode == 2 ? "verify" : "1", address, p.exit);
        return patches;
    }
    if (!hook_params(spec).empty()) {
        throw std::runtime_error("HLE hook '" + std::string(spec) +
                                 "' takes no parameters");
    }
    patches.emplace_back(address, thunk);
    return patches;
}

std::vector<uint32_t> native_hook_addresses(uint32_t address,
                                            std::string_view spec) {
    const NativeThunk thunk = find_native_hook(spec);
    if (thunk == nullptr) {
        throw std::runtime_error("unknown HLE hook '" + std::string(spec) + "'");
    }
    if (thunk == &lz11_loop) {
        // Gate-independent: the verify mode adds a checkpoint at the exit.
        return {address, parse_lz11_params(spec).exit};
    }
    if (!hook_params(spec).empty()) {
        throw std::runtime_error("HLE hook '" + std::string(spec) +
                                 "' takes no parameters");
    }
    return {address};
}

Lz11HookStats lz11_hook_stats() {
    return {g_lz11.calls.load(), g_lz11.native.load(), g_lz11.declined.load(),
            g_lz11.verified.load(), g_lz11.mismatches.load(), g_lz11.bytes.load()};
}

void reset_lz11_hook_stats() {
    g_lz11.calls = 0;
    g_lz11.native = 0;
    g_lz11.declined = 0;
    g_lz11.verified = 0;
    g_lz11.mismatches = 0;
    g_lz11.bytes = 0;
}

const std::map<uint32_t, std::string>& default_hle_hooks() {
    // Mirrors the [hle_hooks] table of configs/wwhd-eu-v0.toml. If you change
    // one, change the other: game_config_test pins the profile's contents and
    // machine_test pins these.
    static const std::map<uint32_t, std::string> hooks{
        {0x0275F480u, "Yaz0Decode"},
    };
    return hooks;
}
} // namespace nwii::runtime
