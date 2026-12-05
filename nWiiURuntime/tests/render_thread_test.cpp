// csrender NWIIU_RENDER_THREAD: ring / ticket fence / ordering rules
// (render_thread.h) on synthetic command streams. No SDL, no GX2.
#include "runtime/render_thread.h"
#include "test_support.h"

#include <array>
#include <atomic>
#include <chrono>
#include <string_view>
#include <thread>
#include <vector>

namespace rt = nwii::runtime::rthread;
using Clock = std::chrono::steady_clock;

namespace {
// A synthetic command: "render" = read the shared guest word it refers to.
struct Command {
    uint32_t id{};
    uint32_t address{};  // index into the fake guest memory
    bool stop{};
};
using Ring = rt::Ring<Command>;

struct Consumer {
    Ring& ring;
    std::vector<std::atomic<uint32_t>>& memory;
    std::vector<uint32_t> order;   // ids in execution order
    std::vector<uint32_t> seen;    // memory value each command read
    std::atomic<bool> hold{false}; // test pauses the consumer
    int throw_at{-1};
    std::thread thread;
    void start() {
        thread = std::thread([this] {
            for (;;) {
                while (hold.load()) std::this_thread::yield();
                Command* c = ring.peek();
                if (c == nullptr) {
                    ring.wait_work(Clock::now() + std::chrono::milliseconds(50));
                    continue;
                }
                const bool stop = c->stop;
                if (!ring.failed() && !stop) {
                    if (static_cast<int>(c->id) == throw_at) {
                        ring.fail();
                    } else {
                        order.push_back(c->id);
                        seen.push_back(memory[c->address].load());
                    }
                }
                ring.complete();
                if (stop) return;
            }
        });
    }
    void stop_and_join(Ring& r) {
        // A failed ring drops commands while it is full: let it empty first
        // so the stop command is published.
        while (r.submitted() - r.completed() >= r.capacity())
            std::this_thread::yield();
        auto& c = r.begin();
        c = {};
        c.stop = true;
        r.commit();
        thread.join();
    }
};

uint64_t submit(Ring& ring, uint32_t id, uint32_t address) {
    auto& c = ring.begin();
    c.id = id;
    c.address = address;
    c.stop = false;
    return ring.commit();
}
} // namespace

static void test_parse_mode() {
    test::require(rt::parse_mode(nullptr) == rt::Mode::off, "unset is off");
    test::require(rt::parse_mode("") == rt::Mode::off, "empty is off");
    test::require(rt::parse_mode("0") == rt::Mode::off, "0 is off");
    test::require(rt::parse_mode("1") == rt::Mode::on, "1 is on");
    test::require(rt::parse_mode("on") == rt::Mode::on, "on");
    test::require(rt::parse_mode("serial") == rt::Mode::serial, "serial");
    test::require(rt::parse_mode("2") == rt::Mode::serial, "2 is serial");
    test::require(rt::parse_mode("yes") == rt::Mode::off, "unknown value is off");
    test::require(std::string_view(rt::fence_name(rt::kFenceSwap)) == "swap", "fence name");
    test::require(std::string_view(rt::fence_name(99)) == "?", "fence name out of range");
}

// One thread: tickets, peek / complete, wrap-around of recycled slots.
static void test_ring_single_thread() {
    Ring ring(4, 0);
    test::require(ring.capacity() == 4, "capacity");
    test::require(ring.peek() == nullptr, "empty ring has no command");
    test::require(ring.drain(), "drain of an empty ring returns at once");
    for (uint32_t round = 0; round < 5; ++round) {
        for (uint32_t i = 0; i < 4; ++i) {
            const uint64_t ticket = submit(ring, round * 4 + i, i);
            test::require(ticket == round * 4 + i + 1, "ticket counts submitted commands");
        }
        test::require(ring.submitted() == (round + 1) * 4, "submitted");
        for (uint32_t i = 0; i < 4; ++i) {
            Command* c = ring.peek();
            test::require(c != nullptr && c->id == round * 4 + i, "FIFO order across wrap");
            ring.complete();
        }
        test::require(ring.peek() == nullptr, "ring empty after the round");
        test::require(ring.completed() == ring.submitted(), "completed catches up");
    }
    test::require(ring.wait(20), "ticket already completed: no wait");
    test::require(ring.stats().max_depth == 4, "max depth");
    test::require(ring.stats().full_waits == 0, "never waited for space");
    test::require(ring.wait_work(Clock::now()) == Ring::Wake::timeout, "empty: timeout");
    ring.interrupt();
    test::require(ring.wait_work(Clock::now() + std::chrono::seconds(5)) ==
                      Ring::Wake::interrupted, "interrupt wakes the consumer once");
    test::require(ring.wait_work(Clock::now()) == Ring::Wake::timeout, "interrupt is consumed");
    submit(ring, 99, 0);
    test::require(ring.wait_work(Clock::now()) == Ring::Wake::work, "work is reported");
}

// Two threads, 20000 commands through a 16-slot ring: every command runs
// once, in submit order (back pressure, parking on both sides).
static void test_order_and_backpressure(uint32_t spin) {
    std::vector<std::atomic<uint32_t>> memory(1);
    Ring ring(16, spin);
    Consumer consumer{ring, memory};
    consumer.start();
    constexpr uint32_t kCount = 20000;
    for (uint32_t i = 0; i < kCount; ++i) {
        submit(ring, i, 0);
        test::require(ring.submitted() - ring.completed() <= 16, "depth never exceeds capacity");
    }
    test::require(ring.drain(), "drain");
    test::require(ring.completed() == kCount, "all completed after drain");
    consumer.stop_and_join(ring);
    test::require(consumer.order.size() == kCount, "each command executed once");
    for (uint32_t i = 0; i < kCount; ++i)
        test::require(consumer.order[i] == i, "execution order equals submit order");
    test::require(ring.stats().max_depth <= 16, "max depth bounded");
}

// The fence rule: a guest write after wait(ticket) is never seen by the
// commands at or before that ticket; without the wait it can be.
static void test_ticket_fence() {
    std::vector<std::atomic<uint32_t>> memory(2);
    Ring ring(64, 0);
    Consumer consumer{ring, memory};
    consumer.start();
    // Hazard shown: the consumer is held, the "guest" rewrites the buffer
    // before the queued draw ran, the draw sees the new bytes.
    consumer.hold = true;
    memory[0] = 1;
    submit(ring, 0, 0);
    memory[0] = 2;  // CPU write after submit, no fence
    consumer.hold = false;
    test::require(ring.drain(), "drain");
    // Fenced: each iteration writes, submits, waits for the ticket, and only
    // then writes the next value. Every command must read its own value.
    for (uint32_t i = 1; i <= 2000; ++i) {
        memory[1] = i;
        const uint64_t ticket = submit(ring, i, 1);
        test::require(ring.wait(ticket), "fence wait");
        test::require(ring.completed() >= ticket, "fence: ticket completed on return");
    }
    consumer.stop_and_join(ring);
    test::require(consumer.seen[0] == 2, "unfenced write is visible to the queued command");
    for (uint32_t i = 1; i <= 2000; ++i)
        test::require(consumer.seen[i] == i, "fenced command read the bytes of its submit");
}

// A ticket taken earlier (list re-record / block release) only waits for the
// commands submitted before it, not for later ones.
static void test_partial_ticket() {
    std::vector<std::atomic<uint32_t>> memory(1);
    Ring ring(64, 0);
    Consumer consumer{ring, memory};
    consumer.hold = true;
    consumer.start();
    for (uint32_t i = 0; i < 10; ++i) submit(ring, i, 0);
    const uint64_t barrier = ring.submitted();  // "list re-recorded here"
    for (uint32_t i = 10; i < 20; ++i) submit(ring, i, 0);
    std::atomic<bool> returned{false};
    std::thread waiter([&] {
        // producer-side wait from another thread is fine for this check:
        // nothing else produces while it runs.
        test::require(ring.wait(barrier), "barrier wait");
        returned = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    test::require(!returned.load(), "barrier holds while the consumer is stopped");
    consumer.hold = false;
    waiter.join();
    test::require(ring.completed() >= barrier, "commands before the barrier are done");
    test::require(ring.drain(), "drain");
    consumer.stop_and_join(ring);
    test::require(consumer.order.size() == 20, "all executed");
}

// Serial mode = wait for every ticket: at most one command is ever queued,
// so the consumer always sees the memory state of its own submit.
static void test_serial_mode() {
    std::vector<std::atomic<uint32_t>> memory(4);
    Ring ring(8, 0);
    Consumer consumer{ring, memory};
    consumer.start();
    for (uint32_t i = 0; i < 3000; ++i) {
        memory[i & 3] = i * 7 + 1;
        test::require(ring.wait(submit(ring, i, i & 3)), "serial wait");
        test::require(ring.submitted() == ring.completed(), "serial: nothing in flight");
    }
    consumer.stop_and_join(ring);
    test::require(ring.stats().max_depth == 1, "serial: depth is always 1");
    for (uint32_t i = 0; i < 3000; ++i)
        test::require(consumer.order[i] == i && consumer.seen[i] == i * 7 + 1,
                      "serial: sync order and sync memory contents");
}

// Consumer error: waiting producers wake up, wait() reports the failure,
// later submits never block even when the ring is full.
static void test_failure_wakes_producer() {
    std::vector<std::atomic<uint32_t>> memory(1);
    Ring ring(4, 0);
    Consumer consumer{ring, memory};
    consumer.throw_at = 5;
    consumer.start();
    bool failed_seen = false;
    for (uint32_t i = 0; i < 200; ++i) {
        const uint64_t ticket = submit(ring, i, 0);
        if (!ring.wait(ticket) && ring.failed()) failed_seen = true;
    }
    test::require(ring.failed(), "ring failed");
    test::require(failed_seen || ring.completed() == ring.submitted(),
                  "wait reported the failure or everything was consumed");
    consumer.stop_and_join(ring);
    test::require(consumer.order.size() == 5, "nothing executes after the failure");
    // No consumer at all, failed ring, more commands than slots: must return.
    Ring dead(2, 0);
    dead.fail();
    for (uint32_t i = 0; i < 10; ++i) submit(dead, i, 0);
    test::require(!dead.drain(), "drain on a failed ring returns false");
    test::require(dead.submitted() <= dead.capacity(), "dropped commands are not published");
}

// Interrupt (the machine's main_wake) returns the consumer without losing
// queued work.
static void test_interrupt_keeps_work() {
    Ring ring(8, 0);
    submit(ring, 1, 0);
    ring.interrupt();
    test::require(ring.wait_work(Clock::now() + std::chrono::seconds(1)) ==
                      Ring::Wake::interrupted, "interrupt first");
    test::require(ring.peek() != nullptr && ring.peek()->id == 1, "work still queued");
    ring.complete();
    std::thread waker([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        ring.interrupt();
    });
    test::require(ring.wait_work(Clock::now() + std::chrono::seconds(5)) ==
                      Ring::Wake::interrupted, "parked consumer is woken by interrupt");
    waker.join();
    std::thread producer([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        submit(ring, 2, 0);
    });
    test::require(ring.wait_work(Clock::now() + std::chrono::seconds(5)) ==
                      Ring::Wake::work, "parked consumer is woken by a commit");
    producer.join();
}

static void test_range_hash() {
    std::array<uint8_t, 37> a{};
    for (size_t i = 0; i < a.size(); ++i) a[i] = static_cast<uint8_t>(i * 3);
    rt::RangeHash h1, h2, h3, h4;
    h1.add(a.data(), a.size());
    h2.add(a.data(), a.size());
    test::require(h1.value == h2.value, "same bytes, same hash");
    a[36] ^= 1;  // tail byte (not a multiple of 8)
    h3.add(a.data(), a.size());
    test::require(h3.value != h1.value, "tail byte change is detected");
    a[36] ^= 1;
    a[0] ^= 0x80;
    h4.add(a.data(), a.size());
    test::require(h4.value != h1.value, "first byte change is detected");
    rt::RangeHash e1, e2;
    e1.add(a.data(), 0);
    e2.add(a.data(), 8);
    test::require(e1.value != e2.value, "length is part of the hash");
    rt::RangeHash o1, o2;
    o1.add(a.data(), 8); o1.add(a.data() + 8, 8);
    o2.add(a.data() + 8, 8); o2.add(a.data(), 8);
    test::require(o1.value != o2.value, "range order is part of the hash");
}

// ---- stage 2b: surface requests without a wait (SurfacePredictor) ----

static void test_surface_predictor() {
    rt::SurfacePredictor p;
    test::require(!p.predict_handled(7), "unknown key: synchronous");
    test::require(!p.resolve(7, false, true), "a synchronous answer is never a misprediction");
    test::require(p.predict_handled(7), "handled answer: queue without a wait next time");
    test::require(!p.predict_handled(8), "other keys stay unknown");
    test::require(!p.resolve(7, true, true), "async + handled: correct prediction");
    test::require(!p.take_new_mispredicts(), "no mispredictions yet");
    test::require(p.resolve(7, true, false), "async + not handled: misprediction");
    test::require(p.mispredicts() == 1, "misprediction counted");
    test::require(!p.predict_handled(7), "after a misprediction the key is synchronous");
    test::require(p.take_new_mispredicts(), "new misprediction reported once");
    test::require(!p.take_new_mispredicts(), "and only once");
    test::require(!p.resolve(7, false, false), "sync + not handled is no misprediction");
    test::require(p.mispredicts() == 1, "count unchanged");
    test::require(!p.predict_handled(0), "key 0 never predicts");
    // bounded table: many keys do not grow memory and old keys age out
    for (uint64_t k = 100; k < 100 + 1000; ++k) p.resolve(k, false, true);
    test::require(p.predict_handled(100 + 999), "recent key kept");
    test::require(!p.predict_handled(100), "oldest key replaced (bounded table)");
}

static void test_parse_surf_async() {
    test::require(rt::parse_surf_async(nullptr) == 0, "unset is off");
    test::require(rt::parse_surf_async("0") == 0, "0 is off");
    test::require(rt::parse_surf_async("1") == 1, "1 = clears only");
    test::require(rt::parse_surf_async("2") == 2, "2 = all kinds");
    test::require(rt::parse_surf_async("3") == 0 && rt::parse_surf_async("12") == 0 &&
                      rt::parse_surf_async("on") == 0, "unknown values are off");
}

static void test_surface_request_key() {
    std::array<uint8_t, 0x74> a{}, b{};
    for (size_t i = 0; i < a.size(); ++i) a[i] = b[i] = static_cast<uint8_t>(i);
    const std::array<uint32_t, 2> w{0x1000, 0x2000};
    const uint64_t k1 = rt::surface_request_key(1, w.data(), w.size(), a.data(), a.size());
    const uint64_t k2 = rt::surface_request_key(1, w.data(), w.size(), b.data(), b.size());
    test::require(k1 == k2 && k1 != 0, "same request, same non-zero key");
    b[0x24] ^= 1;  // image address of the descriptor
    test::require(rt::surface_request_key(1, w.data(), w.size(), b.data(), b.size()) != k1,
                  "descriptor bytes are part of the key");
    test::require(rt::surface_request_key(2, w.data(), w.size(), a.data(), a.size()) != k1,
                  "kind is part of the key");
    const std::array<uint32_t, 2> w2{0x1000, 0x2004};
    test::require(rt::surface_request_key(1, w2.data(), w2.size(), a.data(), a.size()) != k1,
                  "arguments are part of the key");
}

// Two threads, a synthetic GX2 stream: draws make a surface GPU-resident,
// evictions make it not resident, copy requests are handled on the "GPU"
// only when the surface is resident, else the guest-RAM fallback runs. The
// async producer must give the same effect sequence as a fully synchronous
// run, including the mispredictions the evictions cause.
namespace {
struct SurfCmd {
    enum Kind : uint8_t { draw, evict, request, stop } kind{};
    uint32_t id{};
    uint32_t surface{};
    bool async{};
    uint64_t key{};
};
struct Effect {
    uint32_t id;
    bool gpu;  // true: handled on the GPU, false: guest-RAM fallback
    bool operator==(const Effect&) const = default;
};
struct SurfStep {
    SurfCmd::Kind kind;
    uint32_t surface;
};
std::vector<SurfStep> surface_script() {
    std::vector<SurfStep> script;
    uint32_t seed = 12345;
    const auto next = [&] { seed = seed * 1103515245u + 12345u; return (seed >> 16) & 0x7FFF; };
    for (int frame = 0; frame < 400; ++frame) {
        for (uint32_t s = 0; s < 3; ++s) {
            script.push_back({SurfCmd::draw, s});
            script.push_back({SurfCmd::request, s});
        }
        script.push_back({SurfCmd::request, 3});   // never resident: always fallback
        if (next() % 37 == 0) script.push_back({SurfCmd::evict, next() % 3});
        if (next() % 53 == 0) {
            const uint32_t s = next() % 3;
            script.push_back({SurfCmd::evict, s});
            script.push_back({SurfCmd::request, s});  // mispredicted when async
        }
    }
    return script;
}
std::vector<Effect> surface_reference(const std::vector<SurfStep>& script) {
    std::array<bool, 4> resident{};
    std::vector<Effect> effects;
    for (uint32_t i = 0; i < script.size(); ++i) {
        const auto& step = script[i];
        if (step.kind == SurfCmd::draw) resident[step.surface] = true;
        else if (step.kind == SurfCmd::evict) resident[step.surface] = false;
        else effects.push_back({i, resident[step.surface]});
    }
    return effects;
}
}  // namespace

static void test_surface_async_stream(uint32_t spin, bool async_enabled) {
    using SRing = rt::Ring<SurfCmd>;
    SRing ring(64, spin);
    rt::SurfacePredictor predictor;
    std::array<bool, 4> resident{};   // consumer only
    std::vector<Effect> effects;      // consumer only
    std::atomic<bool> answer{false};
    std::thread consumer([&] {
        for (;;) {
            SurfCmd* c = ring.peek();
            if (c == nullptr) {
                ring.wait_work(Clock::now() + std::chrono::milliseconds(50));
                continue;
            }
            const SurfCmd command = *c;
            if (command.kind == SurfCmd::draw) resident[command.surface] = true;
            else if (command.kind == SurfCmd::evict) resident[command.surface] = false;
            else if (command.kind == SurfCmd::request) {
                const bool handled = resident[command.surface];
                const bool mispredict = predictor.resolve(command.key, command.async, handled);
                if (command.async) {
                    // fallback on the render thread when mispredicted
                    test::require(mispredict == !handled, "mispredict iff async and not handled");
                } else {
                    answer.store(handled, std::memory_order_release);
                }
                effects.push_back({command.id, handled});
            }
            ring.complete();
            if (command.kind == SurfCmd::stop) return;
        }
    });
    const auto script = surface_script();
    const auto reference = surface_reference(script);
    uint64_t async_n = 0, drains = 0;
    std::vector<bool> guest_answers;
    for (uint32_t i = 0; i < script.size(); ++i) {
        const auto& step = script[i];
        if (step.kind == SurfCmd::request && predictor.take_new_mispredicts()) {
            ring.drain();
            ++drains;
        }
        const uint64_t key = step.surface + 1;
        const bool async = async_enabled && step.kind == SurfCmd::request &&
                           predictor.predict_handled(key);
        auto& c = ring.begin();
        c = {step.kind, i, step.surface, async, key};
        const uint64_t ticket = ring.commit();
        if (step.kind == SurfCmd::request) {
            if (async) {
                ++async_n;
                guest_answers.push_back(true);
            } else {
                test::require(ring.wait(ticket), "sync request waits");
                guest_answers.push_back(answer.load(std::memory_order_acquire));
            }
        }
    }
    auto& c = ring.begin();
    c = {};
    c.kind = SurfCmd::stop;
    ring.commit();
    consumer.join();
    test::require(effects == reference,
                  "async surface requests: same effects in the same order as sync");
    if (!async_enabled) {
        test::require(predictor.mispredicts() == 0 && async_n == 0, "off: nothing async");
        for (size_t i = 0; i < reference.size(); ++i)
            test::require(guest_answers[i] == reference[i].gpu, "off: guest gets the real answer");
        return;
    }
    test::require(async_n > reference.size() / 2, "most requests are queued without a wait");
    test::require(predictor.mispredicts() >= 1, "the evictions cause mispredictions");
    test::require(drains >= 1 && drains <= predictor.mispredicts(),
                  "each new misprediction batch drains once");
    uint64_t wrong = 0;
    for (size_t i = 0; i < reference.size(); ++i) wrong += guest_answers[i] != reference[i].gpu;
    test::require(wrong == predictor.mispredicts(),
                  "every wrong guest answer is a counted misprediction");
    // surface 3 is never resident: never predicted, never mispredicted
    for (size_t i = 0; i < reference.size(); ++i)
        if (script[reference[i].id].surface == 3)
            test::require(!guest_answers[i], "never-handled key stays synchronous");
}

static void test_parse_ring_slots() {
    test::require(rt::parse_ring_slots(nullptr) == 256, "unset keeps the default");
    test::require(rt::parse_ring_slots("") == 256, "empty keeps the default");
    test::require(rt::parse_ring_slots("2048") == 2048, "a plain number is taken");
    test::require(rt::parse_ring_slots("8") == 64, "clamped up to 64");
    test::require(rt::parse_ring_slots("99999999999999999999") == 4096, "clamped down to 4096");
    test::require(rt::parse_ring_slots("2k") == 256, "junk keeps the default");
    test::require(rt::parse_ring_slots("-1") == 256, "negative keeps the default");
    rt::Ring<int> ring(rt::parse_ring_slots("1500"));
    test::require(ring.capacity() == 2048, "ring rounds up to a power of two");
}

// ---- stage 2c: by-value draw inputs (SnapArena / SnapView) ----

static void test_parse_snap() {
    test::require(rt::parse_snap(nullptr) == 0, "unset is off");
    test::require(rt::parse_snap("") == 0, "empty is off");
    test::require(rt::parse_snap("0") == 0, "0 is off");
    test::require(rt::parse_snap("1") == 1, "1 is on");
    test::require(rt::parse_snap("2") == 0, "unknown level is off");
    test::require(rt::parse_snap("10") == 0, "junk is off");
    test::require(rt::parse_size(nullptr, 64, 4, 1024) == 64, "unset size keeps the default");
    test::require(rt::parse_size("128", 64, 4, 1024) == 128, "size taken");
    test::require(rt::parse_size("1", 64, 4, 1024) == 4, "size clamped up");
    test::require(rt::parse_size("99999999999", 64, 4, 1024) == 1024, "size clamped down");
    test::require(rt::parse_size("12x", 64, 4, 1024) == 64, "junk size keeps the default");
    test::require(std::string_view(rt::fence_name(rt::kFenceSnap)) == "snap", "snap fence name");
}

static void test_snap_view() {
    std::array<uint8_t, 64> base{};
    for (size_t i = 0; i < base.size(); ++i) base[i] = static_cast<uint8_t>(i);
    const std::array<rt::SnapRange, 2> ranges{{{0x1000, 16, 0}, {0x2000, 8, 32}}};
    const rt::SnapView view(ranges.data(), ranges.size(), base.data());
    test::require(!view.empty(), "view with ranges");
    test::require(view.find(0x1000, 16) == base.data(), "whole range");
    test::require(view.find(0x1004, 4) == base.data() + 4, "inside range");
    test::require(view.find(0x2006, 2) == base.data() + 38, "second range");
    test::require(view.find(0x1000, 4) == base.data(), "back to the first range");
    test::require(view.find(0x100E, 4) == nullptr, "crosses the end: live");
    test::require(view.find(0x0FFE, 4) == nullptr, "starts below: live");
    test::require(view.find(0x1010, 1) == nullptr, "just past the end: live");
    test::require(view.find(0x3000, 4) == nullptr, "unrelated: live");
    const rt::SnapView none;
    test::require(none.empty() && none.find(0x1000, 4) == nullptr, "empty view: live");
    // sorted lookup (render-thread scratch) answers exactly like the scan,
    // with overlapping and nested ranges in any order
    uint32_t seed = 99;
    const auto next = [&] { seed = seed * 1103515245u + 12345u; return (seed >> 8) & 0xFFFF; };
    std::vector<uint8_t> big(1 << 16);
    std::vector<rt::SnapView::Sorted> scratch;
    for (int round = 0; round < 50; ++round) {
        std::vector<rt::SnapRange> rs;
        const size_t n = 1 + next() % 60;
        for (size_t i = 0; i < n; ++i)
            rs.push_back({0x10000u + (next() % 0x4000), 1u + next() % 0x800,
                          static_cast<uint64_t>(next() % 0x8000)});
        const rt::SnapView scan(rs.data(), rs.size(), big.data());
        const rt::SnapView sorted(rs.data(), rs.size(), big.data(), &scratch);
        for (int q = 0; q < 400; ++q) {
            const uint32_t a = 0x0FF00u + next() % 0x4A00;
            const uint64_t sz = 1 + next() % 0x100;
            const uint8_t* x = scan.find(a, sz);
            const uint8_t* y = sorted.find(a, sz);
            test::require((x == nullptr) == (y == nullptr), "sorted: same hit / miss");
            if (y != nullptr) {
                // a hit must be inside some range that contains the read
                bool ok = false;
                for (const auto& r : rs)
                    ok |= a >= r.address && a + sz <= uint64_t{r.address} + r.size &&
                          y == big.data() + r.offset + (a - r.address);
                test::require(ok, "sorted: hit maps into a containing range");
            }
        }
    }
}

// One thread: ticket ownership, wrap with padding, waits, overflow.
static void test_snap_arena_single() {
    rt::SnapArena arena(256);
    uint64_t done = 0;
    std::vector<uint64_t> waited;
    const auto completed = [&] { return done; };
    const auto wait = [&](uint64_t t) {
        waited.push_back(t);
        done = t;  // the "consumer" finishes up to t
        return true;
    };
    uint64_t off = 0;
    // command 1: 100 + 60 bytes, command 2: 80 bytes -> 240 of 256 in use
    test::require(arena.alloc(100, 1, completed, wait, &off) != nullptr && off == 0, "first");
    test::require(arena.alloc(60, 1, completed, wait, &off) != nullptr && off == 100, "same cmd");
    test::require(arena.alloc(80, 2, completed, wait, &off) != nullptr && off == 160, "second");
    test::require(arena.in_use() == 240 && waited.empty(), "no wait while it fits");
    // command 3: 40 bytes do not fit the 16-byte tail: pad, wrap to 0, and
    // wait for command 1 (owner of [0, 160)).
    test::require(arena.alloc(40, 3, completed, wait, &off) != nullptr && off == 0, "wrapped");
    test::require(waited.size() == 1 && waited[0] == 1, "waited for the oldest owner only");
    // already completed owners are reclaimed without a wait
    done = 2;
    test::require(arena.alloc(100, 4, completed, wait, &off) != nullptr && off == 40, "reclaimed");
    test::require(waited.size() == 1, "no wait for completed owners");
    // larger than the arena: overflow, read live
    test::require(arena.alloc(300, 5, completed, wait, &off) == nullptr, "too large");
    // only the command's own bytes are left: it cannot wait for itself
    done = 4;
    test::require(arena.alloc(200, 6, completed, wait, &off) != nullptr, "fits after reclaim");
    test::require(arena.alloc(100, 6, completed, wait, &off) == nullptr, "own bytes: overflow");
    const auto stats = arena.take_stats();
    test::require(stats.overflow == 2 && stats.waits == 1 && stats.ranges == 6, "stats");
    // failed consumer: allocation gives up
    rt::SnapArena small(64);
    const auto fail = [](uint64_t) { return false; };
    const auto none = [] { return uint64_t{0}; };
    test::require(small.alloc(64, 1, none, fail, &off) != nullptr, "fills");
    test::require(small.alloc(8, 2, none, fail, &off) == nullptr, "failure: overflow, no hang");
}

// Two threads, a synthetic GX2 stream: each draw reads a "uniform block" and
// a "vertex range" of fake guest memory; the guest rewrites both right after
// queuing the draw (the Color Splash hazard after GX2CopySurface). The
// render thread computes a checksum per draw through the command's SnapView
// (live where a range is not copied). With copies, every checksum must equal
// the synchronous one (bytes at queue time); without, the overtaken draws
// differ. `ring_slots` / `arena_bytes` small = both rings wrap many times
// with the consumer running (the wrap case); `hold` = consumer starts only
// after everything is queued (maximum run-ahead).
namespace {
struct SnapCmd {
    uint32_t id{};
    uint32_t ublock{}, ublock_size{};
    uint32_t vertex{}, vertex_size{};
    bool stop{};
    std::vector<rt::SnapRange> snaps;
};
uint64_t snap_checksum(const std::vector<uint8_t>& memory, const rt::SnapView& view,
                       uint32_t address, uint32_t size) {
    rt::RangeHash hash;
    if (const uint8_t* p = view.find(address, size)) {
        hash.add(p, size);
    } else {
        hash.add(memory.data() + address, size);  // live read
    }
    return hash.value;
}
}  // namespace

static void test_snap_stream(size_t ring_slots, size_t arena_bytes, bool snap, bool hold,
                             uint32_t spin) {
    constexpr uint32_t kDraws = 6000;
    using SRing = rt::Ring<SnapCmd>;
    SRing ring(ring_slots, spin);
    rt::SnapArena arena(arena_bytes);
    // racing plain bytes would be a data race: the guest writes them while
    // the render thread may read them live (the hazard itself), so the
    // "guest memory" is atomics copied into a scratch vector per read.
    std::vector<std::atomic<uint8_t>> guest(1 << 14);
    for (size_t i = 0; i < guest.size(); ++i) guest[i].store(static_cast<uint8_t>(i * 7));
    const auto read_guest = [&](uint32_t address, uint32_t size, uint8_t* out) {
        for (uint32_t i = 0; i < size; ++i) out[i] = guest[address + i].load(std::memory_order_relaxed);
    };
    std::vector<uint64_t> expected(kDraws), got(kDraws);
    std::atomic<bool> held{hold};
    std::thread consumer([&] {
        std::vector<uint8_t> live(guest.size());
        while (held.load()) std::this_thread::yield();
        for (;;) {
            SnapCmd* c = ring.peek();
            if (c == nullptr) {
                ring.wait_work(Clock::now() + std::chrono::milliseconds(50));
                continue;
            }
            if (c->stop) {
                ring.complete();
                return;
            }
            const rt::SnapView view(c->snaps.data(), c->snaps.size(), arena.base());
            read_guest(c->ublock, c->ublock_size, live.data() + c->ublock);
            read_guest(c->vertex, c->vertex_size, live.data() + c->vertex);
            rt::RangeHash h;
            const uint64_t a = snap_checksum(live, view, c->ublock, c->ublock_size);
            const uint64_t b = snap_checksum(live, view, c->vertex, c->vertex_size);
            h.add(reinterpret_cast<const uint8_t*>(&a), 8);
            h.add(reinterpret_cast<const uint8_t*>(&b), 8);
            got[c->id] = h.value;
            // the render thread falls behind now and then (a slow draw), so
            // the producer meets a full arena / ring
            if (c->id % 500 == 499) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            ring.complete();
        }
    });
    uint32_t seed = 777;
    const auto next = [&] { seed = seed * 1103515245u + 12345u; return (seed >> 16) & 0x7FFF; };
    std::vector<uint8_t> scratch(guest.size());
    for (uint32_t id = 0; id < kDraws; ++id) {
        // 8 uniform blocks of 256 bytes at 0x0000..0x07FF, a vertex pool
        // 0x1000..0x3FFF read in ranges of 64..1024 bytes
        const uint32_t ublock = (next() % 8) * 256;
        const uint32_t vsize = 64 + (next() % 16) * 64;
        const uint32_t vertex = 0x1000 + (next() % 8) * 1024;
        SnapCmd& c = ring.begin();
        const uint64_t ticket = ring.submitted() + 1;
        c.id = id;
        c.ublock = ublock;
        c.ublock_size = 256;
        c.vertex = vertex;
        c.vertex_size = vsize;
        c.stop = false;
        c.snaps.clear();
        // synchronous reference: the bytes at queue time
        read_guest(ublock, 256, scratch.data() + ublock);
        read_guest(vertex, vsize, scratch.data() + vertex);
        {
            const rt::SnapView none;
            rt::RangeHash h;
            const uint64_t a = snap_checksum(scratch, none, ublock, 256);
            const uint64_t b = snap_checksum(scratch, none, vertex, vsize);
            h.add(reinterpret_cast<const uint8_t*>(&a), 8);
            h.add(reinterpret_cast<const uint8_t*>(&b), 8);
            expected[id] = h.value;
        }
        if (snap) {
            for (const auto& [address, size] :
                 {std::pair{ublock, 256u}, std::pair{vertex, vsize}}) {
                uint64_t offset = 0;
                uint8_t* to = arena.alloc(
                    size, ticket, [&] { return ring.completed(); },
                    [&](uint64_t t) { return ring.wait(t); }, &offset);
                test::require(to != nullptr, "every range fits the arena");
                read_guest(address, size, to);
                c.snaps.push_back({address, size, offset});
            }
        }
        ring.commit();
        // the guest rewrites what it just queued (no fence, as after a copy)
        for (uint32_t i = 0; i < 256; i += 4) guest[ublock + i].fetch_add(1);
        for (uint32_t i = 0; i < vsize; i += 16) guest[vertex + i].fetch_add(3);
    }
    if (hold) {
        held.store(false);
    }
    auto& stop = ring.begin();
    stop.stop = true;
    stop.snaps.clear();
    ring.commit();
    consumer.join();
    uint32_t differ = 0;
    for (uint32_t id = 0; id < kDraws; ++id) differ += got[id] != expected[id];
    const auto stats = arena.take_stats();
    if (snap) {
        test::require(differ == 0, "copied inputs: every draw renders as the synchronous path");
        test::require(stats.overflow == 0, "no range fell back to live");
        if (arena_bytes < 64 * 1024) {
            test::require(stats.bytes > 4 * arena.capacity(), "the arena wrapped many times");
            test::require(stats.waits > 0, "a full arena waited for the render thread");
        }
    } else if (hold) {
        test::require(differ > kDraws / 2, "without copies the overtaken draws read new bytes");
    }
}

int main() {
    test_parse_mode();
    test_parse_ring_slots();
    test_ring_single_thread();
    test_order_and_backpressure(0);     // park immediately on both sides
    test_order_and_backpressure(2000);  // spin first (the runtime setting)
    test_ticket_fence();
    test_partial_ticket();
    test_serial_mode();
    test_failure_wakes_producer();
    test_interrupt_keeps_work();
    test_range_hash();
    test_surface_predictor();
    test_surface_request_key();
    test_parse_surf_async();
    test_surface_async_stream(0, false);
    test_surface_async_stream(0, true);
    test_surface_async_stream(2000, true);
    test_parse_snap();
    test_snap_view();
    test_snap_arena_single();
    // consumer held: everything queued before anything runs (ring and
    // arena large enough to hold the whole stream)
    test_snap_stream(8192, 16 << 20, false, true, 0);
    test_snap_stream(8192, 16 << 20, true, true, 0);
    // wrap case: 64-slot ring, 8 KB arena, both wrap many times while the
    // render thread runs; producer waits on the arena
    test_snap_stream(64, 8 << 10, true, false, 0);
    test_snap_stream(64, 8 << 10, true, false, 2000);
    return 0;
}
