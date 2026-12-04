// csrender NWIIU_RENDER_THREAD: ring / ticket fence / ordering rules
// (render_thread.h) on synthetic command streams. No SDL, no GX2.
#include "runtime/render_thread.h"
#include "test_support.h"

#include <array>
#include <atomic>
#include <chrono>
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
    return 0;
}
