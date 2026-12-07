// csrender NWIIU_RENDER_THREAD: ring / ticket fence / ordering rules
// (render_thread.h) on synthetic command streams. No SDL, no GX2.
#include "runtime/render_thread.h"
#include "runtime/snap_plan.h"
#include "test_support.h"

#include <array>
#include <atomic>
#include <sys/mman.h>
#include <unistd.h>
#include <chrono>
#include <string_view>
#include <thread>
#include <vector>

namespace rt = nwii::runtime::rthread;
namespace drawprep = nwii::runtime::drawprep;
using nwii::runtime::LatteUniformBlockRef;
using nwii::runtime::LatteVertexInput;
using nwii::runtime::kLatteFetchBlockVectors;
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

// pmfix: the renderer's request key is the request content (kind, mode,
// sub-resource word, descriptor presence and bytes), not where the
// descriptors live. A display-list replayed GX2CopySurface passes copies of
// its two descriptors whose replay-block address moves with the list's other
// payload; with the content key the predictor queues it without a fence from
// its second replay on, while the address key kept fencing.
static void test_surface_op_key_moving_replay_copy() {
    std::array<uint8_t, 2 * 0x74> desc{};
    for (size_t i = 0; i < desc.size(); ++i) desc[i] = static_cast<uint8_t>(i * 7 + 1);
    const auto key = [](const std::array<uint8_t, 2 * 0x74>& d, uint32_t mode = 0,
                        uint32_t sub = 0, uint32_t kind = 1) {
        return rt::surface_op_key(kind, mode, sub, true, true, d.data(), d.size());
    };
    const uint64_t k = key(desc);
    test::require(k != 0 && k == key(desc), "same content, same non-zero key");
    auto moved_image = desc;
    moved_image[0x24] ^= 1;  // source image address inside the descriptor
    test::require(key(moved_image) != k, "descriptor bytes are part of the key");
    auto other_destination = desc;
    other_destination[0x74 + 0x24] ^= 1;
    test::require(key(other_destination) != k, "both descriptors are part of the key");
    test::require(key(desc, 1) != k, "mode is part of the key");
    test::require(key(desc, 0, 1) != k, "sub-resource args are part of the key");
    test::require(key(desc, 0, 0, 3) != k, "kind is part of the key");
    test::require(rt::surface_op_key(1, 0, 0, true, false, desc.data(), 0x74) !=
                      rt::surface_op_key(1, 0, 0, false, true, desc.data(), 0x74),
                  "which descriptor is present is part of the key");

    rt::SurfacePredictor by_content, by_address;
    uint32_t content_fences = 0, address_fences = 0;
    uint32_t seed = 99;
    for (uint32_t frame = 0; frame < 120; ++frame) {
        seed = seed * 1103515245u + 12345u;
        // the list's index / uniform payload in front of the copy this frame
        const uint32_t payload = 16u * ((seed >> 16) % 64u);
        const uint32_t a = 0x10000000u + payload, b = a + 0x90;
        const uint64_t content = key(desc);
        const bool content_async = by_content.predict_handled(content);
        content_fences += content_async ? 0 : 1;
        test::require(!by_content.resolve(content, content_async, true), "handled: no mispredict");
        const std::array<uint32_t, 4> words{a, b, 0, 0};  // the pre-fix key words
        const uint64_t address =
            rt::surface_request_key(1, words.data(), words.size(), desc.data(), desc.size());
        const bool address_async = by_address.predict_handled(address);
        address_fences += address_async ? 0 : 1;
        by_address.resolve(address, address_async, true);
    }
    test::require(content_fences == 1, "content key: only the first replay waits");
    test::require(address_fences > 30, "address key: a moving replayed copy keeps waiting");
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

// review-runtime 2026-12-06: SURF_ASYNC=2 (copies / depth converts without
// the surface fence) is only correct when queued draws carry their inputs by
// value (SNAP >= 1); alone it lets the title's uniform rewrite after a copy
// reach queued draws (docs/env.md). Overriding SNAP=0 under the fast profile
// must not keep level 2. Serial mode never queues without a fence.
static void test_effective_surf_async() {
    test::require(rt::effective_surf_async(2, 2, false) == 2 &&
                      rt::effective_surf_async(2, 1, false) == 2,
                  "level 2 with snapshots stays 2");
    test::require(rt::effective_surf_async(2, 0, false) == 1,
                  "level 2 without snapshots falls back to clears only");
    test::require(rt::effective_surf_async(1, 0, false) == 1 &&
                      rt::effective_surf_async(0, 2, false) == 0,
                  "levels 0 / 1 unchanged");
    test::require(rt::effective_surf_async(2, 2, true) == 0 &&
                      rt::effective_surf_async(1, 0, true) == 0,
                  "serial mode: always fenced");
}

static void test_parse_snap() {
    test::require(rt::parse_snap(nullptr) == 0, "unset is off");
    test::require(rt::parse_snap("") == 0, "empty is off");
    test::require(rt::parse_snap("0") == 0, "0 is off");
    test::require(rt::parse_snap("1") == 1, "1 is on");
    test::require(rt::parse_snap("2") == 2, "2 = only what the shaders read");
    test::require(rt::parse_snap("3") == 0, "unknown level is off");
    test::require(rt::parse_snap("10") == 0, "junk is off");
    // review-runtime 2026-12-06: an empty value is one byte (the
    // terminator); the parsers must not read past it. The string sits at
    // the end of a page whose successor is inaccessible, so a read of
    // value[1] faults (it did in parse_snap before the fix).
    const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    void* map = mmap(nullptr, page * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    test::require(map != MAP_FAILED, "guard page map");
    test::require(mprotect(static_cast<char*>(map) + page, page, PROT_NONE) == 0,
                  "guard page protect");
    char* empty = static_cast<char*>(map) + page - 1;
    *empty = '\0';
    test::require(rt::parse_snap(empty) == 0 && rt::parse_surf_async(empty) == 0 &&
                      rt::parse_mode(empty) == rt::Mode::off &&
                      rt::parse_ring_slots(empty) == 256 && rt::parse_size(empty, 7, 1, 9) == 7,
                  "empty values at a page end are off, no read past the terminator");
    char* one = static_cast<char*>(map) + page - 2;
    one[0] = '2';
    one[1] = '\0';
    test::require(rt::parse_snap(one) == 2 && rt::parse_surf_async(one) == 2,
                  "one-character values at a page end parse");
    munmap(map, page * 2);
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

// ---------------------------------------------------------------- stage 2d
// Synthetic stand-in for Gx2State (the planner only needs these fields).
namespace {
struct TBlock { bool valid{}; uint32_t address{}; uint32_t size{}; };
struct TBuf { bool valid{}; uint32_t address{}; uint32_t size{}; uint32_t stride{}; };
struct TState {
    std::array<uint32_t, 32> vertex_texture_addresses{};
    std::array<uint32_t, 32> pixel_texture_addresses{};
    std::array<uint32_t, 18> pixel_sampler_addresses{};
    std::array<TBlock, 16> vertex_uniform_blocks{};
    std::array<TBlock, 16> pixel_uniform_blocks{};
    std::array<TBuf, 16> attribute_buffers{};
};
struct Planned { uint32_t kind, address; uint64_t size; };
std::vector<Planned> plan_all(const TState& s, const rt::DrawUse& use, const rt::PlanOptions& o,
                              const drawprep::IndexRange& ir) {
    std::vector<Planned> out;
    const auto add = [&](uint32_t kind, uint32_t address, uint64_t size) {
        out.push_back({kind, address, size});
    };
    rt::plan_textures(s, use, o, add);
    rt::plan_blocks(s, use, o, add);
    rt::plan_vertices(s, use, o, ir, add);
    return out;
}
bool has(const std::vector<Planned>& p, uint32_t kind, uint32_t address, uint64_t size) {
    for (const auto& r : p)
        if (r.kind == kind && r.address == address && r.size == size) return true;
    return false;
}
LatteVertexInput vin(uint32_t semantic, uint32_t buffer, uint32_t offset, uint32_t format) {
    LatteVertexInput v;
    v.semantic = semantic;
    v.buffer = buffer;
    v.offset = offset;
    v.data_format = format;
    return v;
}
}  // namespace

static void test_make_draw_use() {
    const std::vector<LatteVertexInput> inputs{vin(0, 0, 0, 47), vin(1, 0, 12, 29), vin(2, 3, 0, 26)};
    const std::vector<uint8_t> instance{0, 0, 1};
    const std::vector<uint32_t> vs_slots{1}, ps_slots{0, 5};
    const std::vector<LatteUniformBlockRef> vrefs{{2, 9}, {2, 0}, {2, 3}, {2, 40}, {4, 1}};
    const std::vector<LatteUniformBlockRef> prefs{{2, 0}};
    const std::vector<uint32_t> vfb{6}, pfb{};
    const auto use = rt::make_draw_use(77, inputs, instance, vs_slots, ps_slots, vrefs, prefs, vfb, pfb);
    test::require(use.content == 77 && !use.full, "content key, not full");
    test::require(use.inputs.size() == 3 && use.inputs[0].bytes == drawprep::element_bytes(47) &&
                      use.inputs[1].offset == 12 && use.inputs[2].instance &&
                      !use.inputs[0].instance,
                  "inputs carry buffer, offset, element bytes and the instance rate");
    test::require(use.vs_slots == 0x2u && use.ps_slots == 0x21u, "slot masks");
    test::require(use.fetch_blocks[0] == (1u << 6) && use.fetch_blocks[1] == 0, "fetch blocks");
    // vertex block 2: vectors 0, 3, 9 cluster (gaps <= 8), 40 alone; block 4; pixel block 2
    test::require(use.blocks.size() == 4, "clusters");
    test::require(use.blocks[0] == rt::UseBlock{0, 2, 0, 10}, "cluster 0..9");
    test::require(use.blocks[1] == rt::UseBlock{0, 2, 40, 41}, "far vector alone");
    test::require(use.blocks[2] == rt::UseBlock{0, 4, 1, 2}, "second block");
    test::require(use.blocks[3] == rt::UseBlock{1, 2, 0, 1}, "pixel stage kept apart");
}

static void test_scan_index_range() {
    uint32_t seed = 4242;
    const auto next = [&] { seed = seed * 1103515245u + 12345u; return seed >> 8; };
    std::vector<uint32_t> scratch;
    for (int round = 0; round < 400; ++round) {
        drawprep::DrawDesc d;
        d.indexed = true;
        const uint32_t types[] = {0, 1, 4, 2};
        d.index_type = types[round % 4];
        d.count = 1 + next() % 300;
        d.offset = round % 7 == 0 ? 0xFFFFFF00u + next() % 0x100 : next() % 5000;
        d.indices = 0x1000;
        std::vector<uint8_t> bytes(d.count * drawprep::index_size(d));
        for (auto& b : bytes) b = static_cast<uint8_t>(next());
        const drawprep::BulkView view{bytes.data(), d.indices};
        const auto want = drawprep::read_indices_impl(view, d, scratch);
        const auto got = rt::scan_index_range(d, bytes.data());
        test::require(got.empty == want.empty && got.min_index == want.min_index &&
                          got.max_index == want.max_index,
                      "index range equals the renderer's (all index types, base vertex wrap)");
    }
    for (const uint32_t offset : {0u, 17u, 0xFFFFFFF0u}) {
        drawprep::DrawDesc d;
        d.count = 40;
        d.offset = offset;
        const drawprep::BulkView none{nullptr, 0};
        const auto want = drawprep::read_indices_impl(none, d, scratch);
        const auto got = rt::scan_index_range(d, nullptr);
        test::require(got.min_index == want.min_index && got.max_index == want.max_index &&
                          !got.empty,
                      "non-indexed range (with wrap)");
    }
    drawprep::DrawDesc empty;
    empty.indexed = true;
    test::require(rt::scan_index_range(empty, nullptr).empty, "no indices: empty");
}

// Partial ranges: exactly the drawn stride span, referenced vectors, sampled
// slots; stage 2c would copy every bound byte.
static void test_plan_partial() {
    TState s;
    s.attribute_buffers[0] = {true, 0x10000, 32 * 1000, 32};  // 1000 vertices
    s.attribute_buffers[3] = {true, 0x40000, 16 * 50, 16};     // instance data
    s.attribute_buffers[5] = {true, 0x50000, 4096, 16};         // bound, unused
    s.vertex_uniform_blocks[2] = {true, 0x20000, 0x800};       // 128 vectors
    s.vertex_uniform_blocks[4] = {true, 0x21000, 0x40};        // 4 vectors
    s.vertex_uniform_blocks[6] = {true, 0x22000, 0x10000};     // fetch block
    s.pixel_uniform_blocks[2] = {true, 0x23000, 0x100};
    s.pixel_uniform_blocks[9] = {true, 0x24000, 0x100};        // bound, unused
    s.pixel_texture_addresses[0] = 0x30000;
    s.pixel_texture_addresses[5] = 0x30100;
    s.pixel_texture_addresses[7] = 0x30200;  // stale slot
    s.pixel_sampler_addresses[0] = 0x31000;
    s.pixel_sampler_addresses[7] = 0x31100;
    s.vertex_texture_addresses[1] = 0x32000;
    s.vertex_texture_addresses[2] = 0x32100;  // stale slot
    const std::vector<LatteVertexInput> inputs{vin(0, 0, 0, 47), vin(1, 0, 12, 29), vin(2, 3, 4, 26)};
    const std::vector<uint8_t> instance{0, 0, 1};
    const std::vector<uint32_t> vs_slots{1}, ps_slots{0, 5};
    const std::vector<LatteUniformBlockRef> vrefs{{2, 9}, {2, 0}, {2, 3}, {2, 40}, {4, 1}, {4, 7}};
    const std::vector<LatteUniformBlockRef> prefs{{2, 0}};
    const std::vector<uint32_t> vfb{6}, pfb{};
    const auto use = rt::make_draw_use(1, inputs, instance, vs_slots, ps_slots, vrefs, prefs, vfb, pfb);
    drawprep::IndexRange ir;
    ir.empty = false;
    ir.min_index = 100;
    ir.max_index = 149;
    const rt::PlanOptions on{true, false, true};
    const auto p = plan_all(s, use, on, ir);
    // vertex: buffer 0 vertices 100..149, whole strides (span signature)
    test::require(has(p, rt::kSnapVertex, 0x10000 + 100 * 32, 50 * 32), "drawn stride span only");
    test::require(has(p, rt::kSnapVertex, 0x40000 + 4, 4), "instance-rate input: one element");
    for (const auto& r : p)
        test::require(!(r.kind == rt::kSnapVertex && r.address >= 0x50000 && r.address < 0x51000),
                      "unused buffer not copied");
    // blocks: cluster 0..9 and 40, block 4 vectors 1..3 (the cluster 1..7 is
    // clipped at the 4-vector size: vector 7 reads as zero, not from memory),
    // fetch block prefix 24 KB
    test::require(has(p, rt::kSnapBlock, 0x20000, 10 * 16), "vector cluster");
    test::require(has(p, rt::kSnapBlock, 0x20000 + 40 * 16, 16), "lone vector");
    test::require(has(p, rt::kSnapBlock, 0x21000 + 16, 3 * 16), "clipped to the block size");
    test::require(has(p, rt::kSnapBlock, 0x22000, kLatteFetchBlockVectors * 16), "fetch prefix");
    test::require(has(p, rt::kSnapBlock, 0x23000, 16), "pixel stage block");
    for (const auto& r : p)
        test::require(!(r.kind == rt::kSnapBlock && r.address == 0x24000), "unused block skipped");
    // textures: sampled slots whole (+ sampler), the stale pixel slot only its
    // dim word (cube mask), the stale vertex slot not at all
    test::require(has(p, rt::kSnapTex, 0x30000, 0x9C) && has(p, rt::kSnapTex, 0x30100, 0x9C),
                  "sampled pixel slots");
    test::require(has(p, rt::kSnapSampler, 0x31000, 0x0C), "sampler of a sampled slot");
    test::require(has(p, rt::kSnapTex, 0x30200, 4), "stale pixel slot: dim word");
    test::require(!has(p, rt::kSnapSampler, 0x31100, 0x0C), "stale sampler skipped");
    test::require(has(p, rt::kSnapTex, 0x32000, 0x9C) && !has(p, rt::kSnapTex, 0x32100, 0x9C),
                  "vertex slots");
    uint64_t total = 0;
    for (const auto& r : p) total += r.size;
    uint64_t bound = 0;  // the stage 2c set
    for (const auto& b : s.attribute_buffers) bound += b.valid ? b.size : 0;
    for (const auto& b : s.vertex_uniform_blocks) bound += b.valid ? b.size : 0;
    for (const auto& b : s.pixel_uniform_blocks) bound += b.valid ? b.size : 0;
    for (const uint32_t a : s.pixel_texture_addresses) bound += a != 0 ? 0x9C : 0;
    for (const uint32_t a : s.vertex_texture_addresses) bound += a != 0 ? 0x9C : 0;
    for (const uint32_t a : s.pixel_sampler_addresses) bound += a != 0 ? 0x0C : 0;
    test::require(total * 3 < bound, "far fewer bytes than the bound ranges");
    // options: no cube words; out-of-range reads; whole buffers without VTX_RANGE
    const auto q = plan_all(s, use, rt::PlanOptions{false, true, false}, ir);
    test::require(!has(q, rt::kSnapTex, 0x30200, 4), "no cube mask: stale slot skipped");
    test::require(has(q, rt::kSnapBlock, 0x21000 + 16, 7 * 16), "UB_OOR: vectors past the size");
    test::require(has(q, rt::kSnapVertex, 0x10000, 32 * 1000), "no VTX_RANGE: whole buffer");
    drawprep::IndexRange huge;
    huge.empty = false;
    huge.min_index = 0;
    huge.max_index = drawprep::max_range_vertices + 5;
    test::require(has(plan_all(s, use, on, huge), rt::kSnapVertex, 0x10000, 32 * 1000),
                  "pathological range: whole buffer (legacy decode)");
    drawprep::IndexRange past;
    past.empty = false;
    past.min_index = 990;
    past.max_index = 1200;  // clamped to the 1000 available vertices
    test::require(has(plan_all(s, use, on, past), rt::kSnapVertex, 0x10000 + 990 * 32, 10 * 32),
                  "range clamped to the available vertices");
}

static void test_use_table() {
    rt::UseTable table;
    const rt::UseTable::Key a{1, 2, 3}, b{1, 2, 4};
    test::require(table.find(a) == nullptr, "unknown key");
    const uint64_t r0 = table.refreshes();
    test::require(table.find(a) == nullptr && table.refreshes() == r0,
                  "an unknown key is not looked up again while nothing is published");
    auto use = std::make_shared<rt::DrawUse>();
    use->content = 5;
    table.publish(a, use);
    test::require(table.find(a) == use && table.find(b) == nullptr, "published key");
    const uint64_t r1 = table.refreshes();
    for (int i = 0; i < 100; ++i) table.find(a);
    test::require(table.refreshes() == r1, "steady state: no lock");
    auto full = std::make_shared<rt::DrawUse>();
    full->full = true;
    table.publish(a, full);
    test::require(table.find(a)->full, "republished key is seen");
    table.publish(a, nullptr);
    test::require(table.find(a) == nullptr, "withdrawn");
    // two threads: a publisher and a reader, the reader never sees a torn use
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        for (uint32_t i = 0; i < 2000; ++i) {
            auto u = std::make_shared<rt::DrawUse>();
            u->content = i;
            u->inputs.assign(i % 7, rt::UseInput{i, i, i, false});
            table.publish({i % 13, 0, 0}, std::move(u));
        }
        stop.store(true);
    });
    while (!stop.load()) {
        for (uint32_t k = 0; k < 13; ++k)
            if (const auto u = table.find({k, 0, 0}))
                for (const auto& in : u->inputs)
                    test::require(in.buffer == u->content, "use consistent");
    }
    writer.join();
}

// The renderer's reads of one draw (independent of the planner): the stream
// span of every input over the drawn range (drawprep::stream_span, which also
// covers the decode), each referenced vector, the fetch-block prefix, the
// descriptors of sampled slots + samplers, word 0 of every bound pixel slot.
namespace {
std::vector<std::pair<uint32_t, uint32_t>> renderer_reads(const TState& s,
                                                          const std::vector<LatteVertexInput>& in,
                                                          const std::vector<uint8_t>& instance,
                                                          const std::vector<uint32_t>& vs_slots,
                                                          const std::vector<uint32_t>& ps_slots,
                                                          const std::vector<LatteUniformBlockRef>& vrefs,
                                                          const std::vector<uint32_t>& vfb,
                                                          const drawprep::IndexRange& ir) {
    std::vector<std::pair<uint32_t, uint32_t>> r;
    for (size_t i = 0; i < in.size(); ++i) {
        const auto& b = s.attribute_buffers[in[i].buffer];
        if (!b.valid) continue;
        const uint32_t stride = instance[i] ? 0 : b.stride;
        const drawprep::StreamKey key{b.address, stride, in[i].offset, in[i].data_format, 0, 0, 0,
                                      ir.min_index, ir.max_index - ir.min_index + 1,
                                      stride == 0 ? 0u : b.size / stride};
        uint64_t lo = 0, hi = 0;
        if (drawprep::stream_span(key, lo, hi))
            r.emplace_back(static_cast<uint32_t>(lo), static_cast<uint32_t>(hi - lo));
    }
    for (const auto& ref : vrefs) {
        const auto& b = s.vertex_uniform_blocks[ref.block];
        if (b.valid && b.size >= 16 && ref.vector <= (b.size - 16) / 16)
            for (uint32_t c = 0; c < 4; ++c) r.emplace_back(b.address + ref.vector * 16 + c * 4, 4);
    }
    for (const uint32_t block : vfb) {
        const auto& b = s.vertex_uniform_blocks[block];
        if (!b.valid) continue;
        const uint32_t words = std::min<uint32_t>(b.size / 4, kLatteFetchBlockVectors * 4);
        for (uint32_t w = 0; w < words; w += 64) r.emplace_back(b.address + w * 4, 4);
    }
    for (const uint32_t slot : ps_slots) {
        if (s.pixel_texture_addresses[slot] == 0) continue;
        for (const uint32_t off : {0x04u, 0x08u, 0x14u, 0x24u, 0x84u, 0x98u})
            r.emplace_back(s.pixel_texture_addresses[slot] + off, 4);
        if (slot < 18 && s.pixel_sampler_addresses[slot] != 0)
            r.emplace_back(s.pixel_sampler_addresses[slot], 0x0C);
    }
    for (const uint32_t slot : vs_slots)
        if (s.vertex_texture_addresses[slot] != 0) r.emplace_back(s.vertex_texture_addresses[slot], 0x9C);
    for (const uint32_t a : s.pixel_texture_addresses)
        if (a != 0) r.emplace_back(a, 4);  // cube mask word
    return r;
}
}  // namespace

// VERIFY-equivalence property: random draws over a shared fake guest memory.
// The guest rewrites every byte of each draw's bound ranges right after
// queuing it; the render thread performs the renderer's reads through the
// narrowed copies, checked by ReadCheck against a whole-range shadow. With
// the stage 2d plan: no read differs from the record-time bytes and none
// misses the copies. With the plan withheld (no copies): the overtaken reads
// differ (the check is sensitive).
static void test_verify_equivalence(bool copies, bool hold) {
    constexpr uint32_t kDraws = 3000;
    constexpr uint32_t kMem = 1u << 20;
    struct Cmd {
        uint32_t id{};
        bool stop{};
        std::vector<std::pair<uint32_t, uint32_t>> reads;
        std::vector<rt::SnapRange> snaps, shadow;
        std::vector<uint8_t> kinds;
    };
    rt::Ring<Cmd> ring(hold ? 4096 : 64, 0);
    rt::SnapArena arena(hold ? (64u << 20) : (1u << 20)), shadow(hold ? (256u << 20) : (8u << 20));
    std::vector<std::atomic<uint8_t>> guest(kMem);
    for (size_t i = 0; i < guest.size(); ++i) guest[i].store(static_cast<uint8_t>(i * 13));
    const auto read_guest = [&](uint32_t address, uint64_t size, uint8_t* out) {
        for (uint64_t i = 0; i < size; ++i) out[i] = guest[address + i].load(std::memory_order_relaxed);
    };
    rt::ReadCheck check;
    std::atomic<bool> held{hold};
    std::thread consumer([&] {
        std::vector<rt::SnapView::Sorted> s1, s2;
        std::vector<uint8_t> live;
        while (held.load()) std::this_thread::yield();
        for (;;) {
            Cmd* c = ring.peek();
            if (c == nullptr) {
                ring.wait_work(Clock::now() + std::chrono::milliseconds(50));
                continue;
            }
            if (c->stop) {
                ring.complete();
                return;
            }
            const rt::SnapView view(c->snaps.data(), c->snaps.size(), arena.base(), &s1);
            const rt::SnapView sh(c->shadow.data(), c->shadow.size(), shadow.base(), &s2);
            check.begin(&sh, c->kinds.data());
            for (const auto& [address, size] : c->reads) {
                // RenderMemory: served by a copy when wholly inside, else live
                if (const uint8_t* p = view.find(address, size)) {
                    check.read(address, size, p, true);
                } else {
                    live.resize(size);
                    read_guest(address, size, live.data());
                    check.read(address, size, live.data(), false);
                }
            }
            check.end();
            if (c->id % 400 == 399) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ring.complete();
        }
    });
    uint32_t seed = copies ? 31337 : 4711;
    const auto next = [&] { seed = seed * 1103515245u + 12345u; return seed >> 8; };
    const int formats[] = {1, 7, 13, 26, 29, 32, 47, 48};
    for (uint32_t id = 0; id < kDraws; ++id) {
        TState s;
        // regions: buffers 0x00000-0x7FFFF, blocks 0x80000-0xBFFFF, textures 0xC0000-
        for (uint32_t b = 0; b < 4; ++b) {
            const uint32_t stride = (1 + next() % 8) * 4;
            const uint32_t verts = 16 + next() % 400;
            s.attribute_buffers[b] = {true, (b * 0x20000) + (next() % 64) * 16, stride * verts, stride};
        }
        for (uint32_t b = 0; b < 8; ++b)
            s.vertex_uniform_blocks[b] = {true, 0x80000 + b * 0x8000, 16 * (1 + next() % 512)};
        for (uint32_t t = 0; t < 32; ++t)
            if (next() % 3 == 0) s.pixel_texture_addresses[t] = 0xC0000 + t * 0x100;
        for (uint32_t t = 0; t < 18; ++t)
            if (s.pixel_texture_addresses[t] != 0) s.pixel_sampler_addresses[t] = 0xC4000 + t * 0x10;
        for (uint32_t t = 0; t < 4; ++t) s.vertex_texture_addresses[t] = 0xC6000 + t * 0x100;
        std::vector<LatteVertexInput> in;
        std::vector<uint8_t> inst;
        for (uint32_t i = 0, n = 1 + next() % 5; i < n; ++i) {
            const uint32_t b = next() % 4;
            const int f = formats[next() % 8];
            const uint32_t eb = drawprep::element_bytes(static_cast<uint32_t>(f));
            const uint32_t stride = s.attribute_buffers[b].stride;
            in.push_back(vin(i, b, eb >= stride ? 0 : (next() % (stride - eb + 1)), static_cast<uint32_t>(f)));
            inst.push_back(next() % 6 == 0 ? 1 : 0);
        }
        std::vector<uint32_t> vs_slots{next() % 4}, ps_slots;
        for (uint32_t t = 0; t < 18; ++t)
            if (s.pixel_texture_addresses[t] != 0 && next() % 3 == 0) ps_slots.push_back(t);
        std::vector<LatteUniformBlockRef> vrefs;
        for (uint32_t i = 0, n = next() % 12; i < n; ++i) vrefs.push_back({next() % 8, next() % 600});
        std::vector<uint32_t> vfb;
        if (next() % 4 == 0) vfb.push_back(next() % 8);
        const auto use = rt::make_draw_use(id + 1, in, inst, vs_slots, ps_slots, vrefs, {}, vfb, {});
        drawprep::IndexRange ir;
        ir.empty = false;
        ir.min_index = next() % 200;
        ir.max_index = ir.min_index + next() % 300;
        Cmd& c = ring.begin();
        const uint64_t ticket = ring.submitted() + 1;
        c.id = id;
        c.stop = false;
        c.snaps.clear();
        c.shadow.clear();
        c.kinds.clear();
        c.reads = renderer_reads(s, in, inst, vs_slots, ps_slots, vrefs, vfb, ir);
        const auto alloc = [&](rt::SnapArena& a, uint64_t size, uint64_t* off) {
            return a.alloc(static_cast<size_t>(size), ticket, [&] { return ring.completed(); },
                           [&](uint64_t t) { return ring.wait(t); }, off);
        };
        if (copies) {
            const rt::PlanOptions o{true, false, true};
            const auto add = [&](uint32_t, uint32_t address, uint64_t size) {
                uint64_t off = 0;
                uint8_t* to = alloc(arena, size, &off);
                test::require(to != nullptr, "plan fits the arena");
                read_guest(address, size, to);
                c.snaps.push_back({address, static_cast<uint32_t>(size), off});
            };
            rt::plan_textures(s, use, o, add);
            rt::plan_blocks(s, use, o, add);
            rt::plan_vertices(s, use, o, ir, add);
        }
        // shadow: every bound range whole (the stage 2c set), by class
        const auto shadow_add = [&](uint32_t kind, uint32_t address, uint64_t size) {
            uint64_t off = 0;
            uint8_t* to = alloc(shadow, size, &off);
            test::require(to != nullptr, "shadow fits");
            read_guest(address, size, to);
            c.shadow.push_back({address, static_cast<uint32_t>(size), off});
            c.kinds.push_back(static_cast<uint8_t>(kind));
        };
        std::vector<std::pair<uint32_t, uint64_t>> bound;
        for (const auto& b : s.attribute_buffers)
            if (b.valid) shadow_add(rt::kSnapVertex, b.address, b.size), bound.emplace_back(b.address, b.size);
        for (const auto& b : s.vertex_uniform_blocks)
            if (b.valid) shadow_add(rt::kSnapBlock, b.address, b.size), bound.emplace_back(b.address, b.size);
        for (const uint32_t a : s.pixel_texture_addresses)
            if (a != 0) shadow_add(rt::kSnapTex, a, 0x9C), bound.emplace_back(a, 0x9C);
        for (const uint32_t a : s.vertex_texture_addresses)
            if (a != 0) shadow_add(rt::kSnapTex, a, 0x9C), bound.emplace_back(a, 0x9C);
        for (const uint32_t a : s.pixel_sampler_addresses)
            if (a != 0) shadow_add(rt::kSnapSampler, a, 0x0C), bound.emplace_back(a, 0x0C);
        ring.commit();
        // the guest rewrites everything it just bound, without a fence
        for (const auto& [address, size] : bound)
            for (uint64_t i = 0; i < size; i += 4) guest[address + i].fetch_add(1);
    }
    held.store(false);
    auto& stop = ring.begin();
    stop.stop = true;
    ring.commit();
    consumer.join();
    uint64_t bad = 0, miss = 0;
    for (size_t k = 0; k < rt::ReadCheck::kKinds; ++k) {
        bad += check.bad(k);
        miss += check.miss(k);
    }
    test::require(check.draws() == kDraws && check.checked() > kDraws, "every read checked");
    if (copies) {
        test::require(bad == 0, "narrowed copies: every read equals the record-time bytes");
        test::require(miss == 0, "narrowed copies cover every renderer read");
    } else {
        test::require(miss > kDraws / 2, "no copies: reads go live");
        if (hold) test::require(bad > kDraws / 2, "no copies: overtaken reads differ (check is sensitive)");
    }
}


// ---------------------------------------------------------------- stage 2e
// DescCache rules on one thread: shared slot for equal bytes, a new slot when
// the guest rewrote the descriptor (the old slot keeps the old bytes), a
// retired slot is reused only after its last command completed, per-frame
// unmapping, misses (too large, address 0, no slot, table full).
static void test_desc_cache_single() {
    constexpr uint32_t kSlots = 2;
    rt::SnapArena arena(256, rt::DescCache::storage_bytes(kSlots));
    test::require(arena.extra() != nullptr && arena.extra_offset() == 256 &&
                      arena.extra_size() == kSlots * rt::DescCache::kStride,
                  "extra region after the circular part");
    rt::DescCache cache(arena.extra(), arena.extra_offset(), kSlots);
    std::array<uint8_t, 0x9C> a{}, b{};
    for (size_t i = 0; i < a.size(); ++i) a[i] = static_cast<uint8_t>(i), b[i] = static_cast<uint8_t>(i * 3);
    const auto at = [&](uint64_t off) { return arena.base() + off; };
    // first use fills, second use with equal bytes shares
    const uint64_t o1 = cache.get(0x1000, 0x9C, a.data(), 1, 0);
    test::require(o1 != rt::DescCache::kMiss && o1 >= arena.extra_offset(), "fill");
    test::require(std::memcmp(at(o1), a.data(), a.size()) == 0, "slot holds the bytes");
    test::require(cache.get(0x1000, 0x9C, a.data(), 2, 0) == o1, "equal bytes: same slot");
    // a different size at the same address is a different key
    const uint64_t o4 = cache.get(0x1000, 4, a.data(), 2, 0);
    test::require(o4 != rt::DescCache::kMiss && o4 != o1, "size is part of the key");
    // guest rewrote the descriptor: no free slot left (2 slots, both mapped or
    // retired with ticket 2 not completed) -> miss, never the old slot
    test::require(cache.get(0x1000, 0x9C, b.data(), 3, 1) == rt::DescCache::kMiss,
                  "rewrite while the old slot is in flight and no slot is free: miss");
    test::require(std::memcmp(at(o1), a.data(), a.size()) == 0, "queued commands keep the old bytes");
    // ticket 2 completed: the retired slot is free again and takes the new bytes
    const uint64_t o2 = cache.get(0x1000, 0x9C, b.data(), 3, 2);
    test::require(o2 == o1, "retired slot reused only after its last ticket completed");
    test::require(std::memcmp(at(o2), b.data(), b.size()) == 0, "new bytes");
    test::require(cache.get(0x1000, 0x9C, b.data(), 4, 2) == o2, "new bytes shared");
    auto st = cache.take_stats();
    test::require(st.fills == 3 && st.hits == 2 && st.rewrites == 1 && st.misses == 1, "stats");
    // misses: too large, address 0
    test::require(cache.get(0x2000, rt::DescCache::kStride + 1, a.data(), 5, 4) == rt::DescCache::kMiss,
                  "larger than a slot");
    test::require(cache.get(0, 0x9C, a.data(), 5, 4) == rt::DescCache::kMiss, "address 0");
    // frame boundary: everything used this frame stays mapped
    cache.end_frame();
    test::require(cache.mapped() == 2, "used addresses stay mapped");
    cache.end_frame();  // nothing used in this frame
    test::require(cache.mapped() == 0, "unused addresses are unmapped");
    // their slots (last tickets 4 and 2) free only once completed
    test::require(cache.get(0x3000, 0x9C, a.data(), 6, 3) != rt::DescCache::kMiss,
                  "slot of ticket 2 freed");
    test::require(cache.get(0x4000, 0x9C, a.data(), 6, 3) == rt::DescCache::kMiss,
                  "slot of ticket 4 still in flight");
    test::require(cache.get(0x4000, 0x9C, a.data(), 6, 4) != rt::DescCache::kMiss,
                  "free once ticket 4 completed");
    // every slot mapped: misses; the table stays at most half full
    rt::SnapArena one(64, rt::DescCache::storage_bytes(1));
    rt::DescCache tiny(one.extra(), one.extra_offset(), 1);
    uint32_t misses = 0;
    for (uint32_t i = 1; i <= 20; ++i) misses += tiny.get(i * 0x100, 0x0C, a.data(), i, i) == rt::DescCache::kMiss;
    test::require(misses == 19 && tiny.mapped() == 8, "no free slot: misses; table bounded");
}

// Two threads, a synthetic stream of draws that each bind 3 of 24 descriptors
// (0x9C, 0xAC or 0x0C bytes). The guest rewrites a random descriptor after
// most draws, i.e. in the middle of a frame while earlier draws are queued.
// The render thread reads each bound descriptor through the command's view
// (shared DescCache slot, or the arena copy on a miss) and checks it against
// the bytes at queue time. Few slots + a small ring force slot reuse, waits
// and misses; `hold` queues everything before the render thread starts.
static void test_desc_cache_stream(uint32_t slots, size_t ring_slots, bool hold) {
    constexpr uint32_t kDraws = 20000, kDescs = 24, kFrame = 500;
    using SRing = rt::Ring<SnapCmd>;
    SRing ring(ring_slots, 0);
    rt::SnapArena arena(hold ? (16u << 20) : (1u << 20), rt::DescCache::storage_bytes(slots));
    rt::DescCache cache(arena.extra(), arena.extra_offset(), slots);
    std::vector<std::atomic<uint8_t>> guest(kDescs * 0x100);
    for (size_t i = 0; i < guest.size(); ++i) guest[i].store(static_cast<uint8_t>(i * 13));
    const auto size_of = [](uint32_t d) { return d % 3 == 0 ? 0xACu : d % 3 == 1 ? 0x9Cu : 0x0Cu; };
    const auto read_guest = [&](uint32_t address, uint32_t size, uint8_t* out) {
        for (uint32_t i = 0; i < size; ++i) out[i] = guest[address + i].load(std::memory_order_relaxed);
    };
    // the command carries what it binds (3 descriptors) in ublock/vertex/id
    struct Bind { std::array<uint32_t, 3> d; std::array<uint64_t, 3> want; };
    std::vector<Bind> binds(kDraws);
    std::atomic<uint32_t> bad{0}, unserved{0};
    std::atomic<bool> held{hold};
    std::thread consumer([&] {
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
            const Bind& b = binds[c->id];
            for (size_t k = 0; k < 3; ++k) {
                const uint32_t address = b.d[k] * 0x100;
                const uint8_t* p = view.find(address, size_of(b.d[k]));
                if (p == nullptr) {
                    ++unserved;
                    continue;
                }
                rt::RangeHash h;
                h.add(p, size_of(b.d[k]));
                bad += h.value != b.want[k];
            }
            if (c->id % 997 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ring.complete();
        }
    });
    uint32_t seed = 4242;
    const auto next = [&] { seed = seed * 1103515245u + 12345u; return (seed >> 16) & 0x7FFF; };
    uint8_t scratch[0x100];
    uint64_t arena_copies = 0;
    for (uint32_t id = 0; id < kDraws; ++id) {
        if (id % kFrame == 0 && id != 0) cache.end_frame();
        SnapCmd& c = ring.begin();
        const uint64_t ticket = ring.submitted() + 1;
        const uint64_t done = ring.completed();
        c.id = id;
        c.stop = false;
        c.snaps.clear();
        Bind& b = binds[id];
        for (size_t k = 0; k < 3; ++k) {
            b.d[k] = next() % kDescs;
            const uint32_t address = b.d[k] * 0x100, size = size_of(b.d[k]);
            read_guest(address, size, scratch);  // queue-time bytes (synchronous reference)
            rt::RangeHash h;
            h.add(scratch, size);
            b.want[k] = h.value;
            bool dup = false;
            for (const auto& r : c.snaps) dup |= r.address == address;
            if (dup) continue;
            uint64_t off = cache.get(address, size, scratch, ticket, done);
            if (off == rt::DescCache::kMiss) {
                uint8_t* to = arena.alloc(size, ticket, [&] { return ring.completed(); },
                                          [&](uint64_t t) { return ring.wait(t); }, &off);
                test::require(to != nullptr, "arena fallback fits");
                std::memcpy(to, scratch, size);
                ++arena_copies;
            }
            c.snaps.push_back({address, size, off});
        }
        ring.commit();
        // the guest rewrites a descriptor mid-frame (often one just queued)
        if (next() % 4 != 0) {
            const uint32_t d = next() % 4 == 0 ? b.d[0] : next() % kDescs;
            guest[d * 0x100 + next() % size_of(d)].fetch_add(1);
        }
    }
    held.store(false);
    auto& stop = ring.begin();
    stop.stop = true;
    stop.snaps.clear();
    ring.commit();
    consumer.join();
    const auto st = cache.take_stats();
    test::require(bad.load() == 0, "every descriptor read equals its queue-time bytes");
    test::require(unserved.load() == 0, "every bound descriptor was served by the view");
    test::require(st.hits > kDraws / 2, "most uses shared a slot");
    test::require(st.rewrites > 1000, "mid-frame rewrites took new slots");
    if (slots <= 32) test::require(st.misses > 0 && arena_copies > 0, "few slots: misses fell back to copies");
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
    test_surface_op_key_moving_replay_copy();
    test_parse_surf_async();
    test_surface_async_stream(0, false);
    test_surface_async_stream(0, true);
    test_surface_async_stream(2000, true);
    test_parse_snap();
    test_effective_surf_async();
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
    // stage 2d
    test_make_draw_use();
    test_scan_index_range();
    test_plan_partial();
    test_use_table();
    test_verify_equivalence(true, true);    // everything queued first
    test_verify_equivalence(true, false);   // ring + arenas wrap while running
    test_verify_equivalence(false, true);   // sensitivity: no copies
    // stage 2e
    test_desc_cache_single();
    test_desc_cache_stream(4096, 32768, true);  // everything queued first
    test_desc_cache_stream(4096, 64, false);    // ring wraps while running
    test_desc_cache_stream(16, 64, false);      // slots scarce: reuse + misses
    return 0;
}
