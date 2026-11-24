#include "runtime/flightrec.h"
#include "test_support.h"

#include <unistd.h>

#include <filesystem>
#include <string>

namespace {
using namespace nwii::runtime::flightrec;

std::string temp_path(const char* name) {
    return (std::filesystem::temp_directory_path() /
            (std::string(name) + std::to_string(::getpid()) + ".nwflrec"))
        .string();
}

void test_ring_wrap_order_and_fields() {
    Recorder recorder(16, 3, 2);
    recorder.set_swap(7);
    Ring* ring = recorder.new_ring("main thread");
    test::require(ring != nullptr, "ring allocated");
    for (uint64_t i = 0; i < 16 + 5; ++i) {  // N + k records
        recorder.record(ring, EvDraw, i, i * 2, i * 3, i * 4, 9);
    }
    const auto path = temp_path("fr_wrap");
    test::require(recorder.dump(path.c_str(), "unit test", 0), "dump written");
    DumpFile file;
    test::require(read_dump(path, file), "dump decodes");
    std::filesystem::remove(path);
    test::require(file.header.swap == 7 && file.header.level == 2 &&
                      file.header.record_size == 48 &&
                      std::string(file.header.why) == "unit_test",
                  "header fields");
    // ring 0 (shared, empty) + one thread ring
    test::require(file.rings.size() == 2, "two rings in the dump");
    const auto& data = file.rings[1];
    test::require(std::string(data.header.name) == "main_thread" &&
                      data.header.head == 21 && data.header.count == 16 &&
                      data.records.size() == 16,
                  "wrapped ring keeps the last N records");
    bool ordered = true;
    for (size_t i = 0; i < data.records.size(); ++i) {
        const auto& r = data.records[i];
        const uint64_t expect = 5 + i;  // oldest surviving record first
        ordered = ordered && r.a[0] == expect && r.a[1] == expect * 2 &&
                  r.a[2] == expect * 3 && r.a[3] == expect * 4 &&
                  r.ev == EvDraw && r.swap == 7 && r.flags == 9 && r.tid == 1;
        if (i > 0) {
            ordered = ordered && r.t >= data.records[i - 1].t;
        }
    }
    test::require(ordered, "records ordered oldest first with all fields");
}

void test_unwrapped_ring_and_shared_ring() {
    Recorder recorder(32, 2, 1);
    Ring* ring = recorder.new_ring("t");
    recorder.record(ring, EvSwap, 1, 2, 3, 4);
    recorder.record_shared(EvNote, 11, 12, 13, 14);
    test::require(recorder.new_ring("extra") == nullptr,
                  "ring cap reached returns nullptr");
    const auto path = temp_path("fr_shared");
    test::require(recorder.dump(path.c_str(), "x", 0), "dump written");
    DumpFile file;
    test::require(read_dump(path, file), "dump decodes");
    std::filesystem::remove(path);
    test::require(file.rings.size() == 2 && file.rings[0].header.shared == 1 &&
                      file.rings[0].records.size() == 1 &&
                      file.rings[0].records[0].a[2] == 13 &&
                      file.rings[1].records.size() == 1 &&
                      file.rings[1].records[0].ev == EvSwap,
                  "shared and thread rings each hold their records");
}

void test_movie_event_id_is_appended() {
    test::require(EvMovie == EvNote + 1 && EvMovie < EvCount,
                  "EvMovie appended after EvNote, ids stay stable");
    Recorder recorder(8, 1, 0);
    Ring* ring = recorder.new_ring("m");
    recorder.record(ring, EvMovie, 77, 2, 5, 0);
    const auto path = temp_path("fr_movie");
    test::require(recorder.dump(path.c_str(), "x", 0), "dump written");
    DumpFile file;
    test::require(read_dump(path, file), "dump decodes");
    std::filesystem::remove(path);
    test::require(file.rings.size() == 1 && file.rings[0].records.size() == 1 &&
                      file.rings[0].records[0].ev == EvMovie &&
                      file.rings[0].records[0].a[0] == 77,
                  "movie record round trips");
}

void test_swap_triggers_fire_once() {
    SwapTriggers triggers;
    triggers.parse("10, 20,x");
    test::require(triggers.size() == 2, "parse stops at junk");
    test::require(!triggers.take(9), "before the first trigger");
    test::require(triggers.take(10), "first trigger fires");
    test::require(!triggers.take(11), "first trigger is one-shot");
    test::require(triggers.take(25), "second trigger fires when passed");
    test::require(!triggers.take(26), "all fired");
}

void test_hash_is_stable_and_distinct() {
    test::require(hash_str("GX2DrawEx") == hash_str("GX2DrawEx") &&
                      hash_str("GX2DrawEx") != hash_str("GX2SetViewport"),
                  "name hash stable and distinct");
}
}  // namespace

int main() {
    test_ring_wrap_order_and_fields();
    test_unwrapped_ring_and_shared_ring();
    test_movie_event_id_is_appended();
    test_swap_triggers_fire_once();
    test_hash_is_stable_and_distinct();
}
