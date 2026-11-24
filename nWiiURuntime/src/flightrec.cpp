#include "runtime/flightrec.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>

#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace nwii::runtime::flightrec {

namespace {
uint64_t now_ns() noexcept {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

uint64_t round_pow2(uint64_t value) noexcept {
    uint64_t result = 16;
    while (result < value) {
        result <<= 1;
    }
    return result;
}

bool write_all(int fd, const void* data, size_t size) noexcept {
    const auto* bytes = static_cast<const uint8_t*>(data);
    while (size > 0) {
        const ssize_t written = ::write(fd, bytes, std::min<size_t>(size, 1u << 24));
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            return false;
        }
        bytes += written;
        size -= static_cast<size_t>(written);
    }
    return true;
}

void copy_name(char* destination, size_t capacity, const char* source) noexcept {
    size_t i = 0;
    for (; source != nullptr && source[i] != '\0' && i + 1 < capacity; ++i) {
        const char c = source[i];
        destination[i] = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                 (c >= '0' && c <= '9') || c == '_' || c == '-'
                             ? c
                             : '_';
    }
    destination[i] = '\0';
}
}  // namespace

uint64_t hash_str(const char* text) noexcept {
    uint64_t hash = 1469598103934665603ull;
    for (; text != nullptr && *text != '\0'; ++text) {
        hash = (hash ^ static_cast<uint8_t>(*text)) * 1099511628211ull;
    }
    return hash;
}

Recorder::Recorder(uint64_t records_per_ring, uint32_t max_rings,
                   uint32_t level)
    : max_rings_(std::max<uint32_t>(max_rings, 1)),
      capacity_(round_pow2(records_per_ring)), level_(level) {
    rings_ = new Ring[max_rings_];
    for (uint32_t i = 0; i < max_rings_; ++i) {
        void* memory = ::mmap(nullptr, capacity_ * sizeof(Record),
                              PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON,
                              -1, 0);
        rings_[i].rec = memory == MAP_FAILED ? nullptr
                                             : static_cast<Record*>(memory);
        rings_[i].mask = capacity_ - 1;
        rings_[i].index = i;
    }
    rings_[0].shared = 1;
    copy_name(rings_[0].name, sizeof(rings_[0].name), "shared");
}

Recorder::~Recorder() {
    for (uint32_t i = 0; i < max_rings_; ++i) {
        if (rings_[i].rec != nullptr) {
            ::munmap(rings_[i].rec, capacity_ * sizeof(Record));
        }
    }
    delete[] rings_;
}

Ring* Recorder::new_ring(const char* name) noexcept {
    const uint32_t index = ring_count_.fetch_add(1, std::memory_order_relaxed);
    if (index >= max_rings_ || rings_[index].rec == nullptr) {
        return nullptr;
    }
    Ring* ring = &rings_[index];
    ring->os_tid = static_cast<uint64_t>(
        reinterpret_cast<uintptr_t>(pthread_self()));
    copy_name(ring->name, sizeof(ring->name), name);
    return ring;
}

void Recorder::record(Ring* ring, uint16_t ev, uint64_t a0, uint64_t a1,
                      uint64_t a2, uint64_t a3, uint8_t flags) noexcept {
    if (ring == nullptr || ring->rec == nullptr) {
        record_shared(ev, a0, a1, a2, a3);
        return;
    }
    const uint64_t head = ring->head.load(std::memory_order_relaxed);
    Record& slot = ring->rec[head & ring->mask];
    slot.t = now_ns();
    slot.swap = swap_.load(std::memory_order_relaxed);
    slot.ev = ev;
    slot.tid = static_cast<uint8_t>(ring->index);
    slot.flags = flags;
    slot.a[0] = a0;
    slot.a[1] = a1;
    slot.a[2] = a2;
    slot.a[3] = a3;
    ring->head.store(head + 1, std::memory_order_release);
}

void Recorder::record_shared(uint16_t ev, uint64_t a0, uint64_t a1,
                             uint64_t a2, uint64_t a3) noexcept {
    Ring& ring = rings_[0];
    if (ring.rec == nullptr) {
        return;
    }
    const uint64_t head = ring.head.fetch_add(1, std::memory_order_relaxed);
    Record& slot = ring.rec[head & ring.mask];
    slot.t = now_ns();
    slot.swap = swap_.load(std::memory_order_relaxed);
    slot.ev = ev;
    slot.tid = 0;
    slot.flags = 0;
    slot.a[0] = a0;
    slot.a[1] = a1;
    slot.a[2] = a2;
    slot.a[3] = a3;
}

bool Recorder::dump(const char* path, const char* why, int sig) const noexcept {
    const int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return false;
    }
    const uint32_t used = std::min(ring_count_.load(std::memory_order_relaxed),
                                   max_rings_);
    FileHeader header{};
    std::memcpy(header.magic, "NWFLREC1", 8);
    header.version = 1;
    header.record_size = sizeof(Record);
    header.rings = used;
    header.sig = sig;
    header.pid = static_cast<int32_t>(::getpid());
    header.swap = swap_.load(std::memory_order_relaxed);
    header.level = level_;
    header.t_dump = now_ns();
    copy_name(header.why, sizeof(header.why), why);
    bool ok = write_all(fd, &header, sizeof(header));
    for (uint32_t i = 0; ok && i < used; ++i) {
        const Ring& ring = rings_[i];
        const uint64_t head = ring.head.load(std::memory_order_acquire);
        const uint64_t count = ring.rec == nullptr ? 0 : std::min(head, capacity_);
        RingHeader ring_header{};
        ring_header.index = ring.index;
        ring_header.shared = ring.shared;
        ring_header.os_tid = ring.os_tid;
        ring_header.capacity = capacity_;
        ring_header.head = head;
        ring_header.count = count;
        std::memcpy(ring_header.name, ring.name, sizeof(ring_header.name));
        ok = write_all(fd, &ring_header, sizeof(ring_header));
        if (!ok || count == 0) {
            continue;
        }
        // Oldest first: [start, capacity) then [0, start) when wrapped.
        const uint64_t start = (head - count) & ring.mask;
        const uint64_t first = std::min(count, capacity_ - start);
        ok = write_all(fd, ring.rec + start, first * sizeof(Record)) &&
             write_all(fd, ring.rec, (count - first) * sizeof(Record));
    }
    ::close(fd);
    return ok;
}

void SwapTriggers::parse(const char* text) {
    while (text != nullptr && *text != '\0') {
        char* end = nullptr;
        const auto value = std::strtoull(text, &end, 10);
        if (end == text) {
            break;
        }
        values_.push_back(static_cast<uint32_t>(value));
        fired_.push_back(false);
        text = end;
        while (*text == ',' || *text == ' ') {
            ++text;
        }
    }
}

bool SwapTriggers::take(uint32_t swap) {
    bool fire = false;
    for (size_t i = 0; i < values_.size(); ++i) {
        if (!fired_[i] && swap >= values_[i]) {
            fired_[i] = true;
            fire = true;
        }
    }
    return fire;
}

bool read_dump(const std::string& path, DumpFile& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    in.read(reinterpret_cast<char*>(&out.header), sizeof(out.header));
    if (!in || std::memcmp(out.header.magic, "NWFLREC1", 8) != 0 ||
        out.header.record_size != sizeof(Record)) {
        return false;
    }
    out.rings.clear();
    for (uint32_t i = 0; i < out.header.rings; ++i) {
        RingData ring;
        in.read(reinterpret_cast<char*>(&ring.header), sizeof(ring.header));
        if (!in) {
            return false;
        }
        ring.records.resize(ring.header.count);
        in.read(reinterpret_cast<char*>(ring.records.data()),
                static_cast<std::streamsize>(ring.header.count * sizeof(Record)));
        if (!in) {
            return false;
        }
        out.rings.push_back(std::move(ring));
    }
    return true;
}

// ---- process-wide recorder ---------------------------------------------
namespace {
Recorder* g_recorder = nullptr;
std::once_flag g_once;
std::string g_dir = "flightrec";
SwapTriggers g_triggers;
std::mutex g_trigger_mutex;
std::atomic<bool> g_fallback_dumped{false};
uint32_t g_max_dumps = 8;
thread_local Ring* t_ring = nullptr;
thread_local bool t_ring_failed = false;
struct sigaction g_old_abrt, g_old_segv, g_old_bus, g_old_term, g_old_info;
char g_dump_prefix[600];

void dump_now(const char* why, int sig) noexcept {
    if (g_recorder == nullptr) {
        return;
    }
    const uint32_t number = g_recorder->take_dump_number();
    if (number >= g_max_dumps) {
        return;
    }
    char path[700];
    // async-signal-safe path build: prefix + number + why
    size_t length = 0;
    for (const char* p = g_dump_prefix; *p != '\0' && length < 600; ++p) {
        path[length++] = *p;
    }
    path[length++] = '.';
    char digits[12];
    size_t n = 0;
    uint32_t value = number;
    do {
        digits[n++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0 && n < sizeof(digits));
    while (n > 0) {
        path[length++] = digits[--n];
    }
    path[length++] = '.';
    char clean[32];
    copy_name(clean, sizeof(clean), why);
    for (const char* p = clean; *p != '\0'; ++p) {
        path[length++] = *p;
    }
    const char suffix[] = ".nwflrec";
    for (const char* p = suffix; *p != '\0'; ++p) {
        path[length++] = *p;
    }
    path[length] = '\0';
    g_recorder->dump(path, why, sig);
}

void chain(const struct sigaction& old, int sig, siginfo_t* info, void* ctx) {
    if ((old.sa_flags & SA_SIGINFO) != 0 && old.sa_sigaction != nullptr) {
        old.sa_sigaction(sig, info, ctx);
    } else if (old.sa_handler != SIG_DFL && old.sa_handler != SIG_IGN &&
               old.sa_handler != nullptr) {
        old.sa_handler(sig);
    }
}

void fatal_handler(int sig, siginfo_t* info, void* ctx) {
    dump_now(sig == SIGABRT ? "abort" : sig == SIGTERM ? "sigterm" : "crash", sig);
    const struct sigaction* old =
        sig == SIGABRT ? &g_old_abrt
                       : sig == SIGSEGV ? &g_old_segv
                                        : sig == SIGBUS ? &g_old_bus : &g_old_term;
    chain(*old, sig, info, ctx);
    // Restore the default action and re-raise so the exit status is honest.
    struct sigaction dfl {};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(sig, &dfl, nullptr);
    raise(sig);
}

#ifdef SIGINFO
void info_handler(int sig, siginfo_t* info, void* ctx) {
    dump_now("siginfo", sig);
    chain(g_old_info, sig, info, ctx);
}
#endif

void install(int sig, void (*fn)(int, siginfo_t*, void*),
             struct sigaction& old) {
    struct sigaction sa {};
    sa.sa_sigaction = fn;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, &old);
}

void at_exit() { dump_now("exit", 0); }
}  // namespace

namespace detail {
bool init() noexcept {
    std::call_once(g_once, [] {
        int level = 0;
        if (const char* value = std::getenv("NWIIU_FLIGHTREC")) {
            level = std::clamp(std::atoi(value), 0, 2);
        }
        if (level != 0) {
            uint64_t records = level >= 2 ? 65536 : 16384;
            if (const char* value = std::getenv("NWIIU_FLIGHTREC_N")) {
                const auto parsed = std::strtoull(value, nullptr, 10);
                if (parsed != 0) {
                    records = parsed;
                }
            }
            if (const char* value = std::getenv("NWIIU_FLIGHTREC_DIR")) {
                g_dir = value;
            }
            if (const char* value = std::getenv("NWIIU_FLIGHTREC_MAXDUMPS")) {
                g_max_dumps = static_cast<uint32_t>(std::atoi(value));
            }
            g_triggers.parse(std::getenv("NWIIU_FLIGHTREC_TRIGGER"));
            ::mkdir(g_dir.c_str(), 0755);
            std::snprintf(g_dump_prefix, sizeof(g_dump_prefix), "%s/flightrec_%d",
                          g_dir.c_str(), static_cast<int>(::getpid()));
            g_recorder = new Recorder(records, 17, static_cast<uint32_t>(level));
            std::atexit(at_exit);
            install(SIGABRT, fatal_handler, g_old_abrt);
            install(SIGSEGV, fatal_handler, g_old_segv);
            install(SIGBUS, fatal_handler, g_old_bus);
            install(SIGTERM, fatal_handler, g_old_term);
#ifdef SIGINFO
            install(SIGINFO, info_handler, g_old_info);
#endif
        }
        g_level.store(level, std::memory_order_release);
    });
    return g_level.load(std::memory_order_relaxed) != 0;
}

Ring* thread_ring() noexcept {
    if (t_ring == nullptr && !t_ring_failed && g_recorder != nullptr) {
        t_ring = g_recorder->new_ring("thread");
        t_ring_failed = t_ring == nullptr;
    }
    return t_ring;
}

void record(Ring* ring, uint16_t ev, uint64_t a0, uint64_t a1, uint64_t a2,
            uint64_t a3, uint8_t flags) noexcept {
    if (g_recorder == nullptr) {
        return;
    }
    if (ring == nullptr) {
        ring = thread_ring();
    }
    g_recorder->record(ring, ev, a0, a1, a2, a3, flags);
}
}  // namespace detail

void note_swap(uint64_t draws) noexcept {
    if (!on() || g_recorder == nullptr) {
        return;
    }
    const uint32_t swap = g_recorder->swap() + 1;
    g_recorder->set_swap(swap);
    rec(EvSwap, swap, draws);
    bool fire = false;
    {
        std::lock_guard lock(g_trigger_mutex);
        fire = g_triggers.take(swap);
    }
    if (fire) {
        trigger("swap");
    }
}

void note_fallback(const char* reason, uint64_t draws) noexcept {
    if (!on()) {
        return;
    }
    rec(EvFallback, hash_str(reason), draws);
    if (!g_fallback_dumped.exchange(true)) {
        trigger("fallback");
    }
}

void trigger(const char* why) noexcept {
    if (!on()) {
        return;
    }
    rec(EvTrigger, hash_str(why));
    dump_now(why, 0);
}

}  // namespace nwii::runtime::flightrec
