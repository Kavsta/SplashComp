// pmspike: NWIIU_FRAME_COST accumulator (frame_cost.h), synthetic timings.
#include "runtime/frame_cost.h"
#include "runtime/host_pc_sample.h"
#include "test_support.h"

#include <algorithm>
#include <cstdlib>
#include <string>

namespace fc = nwii::runtime::framecost;

// cscemu NWIIU_FRAME_COST=2: window averages per bucket and per guest thread
static void test_window() {
    fc::WindowAgg w;
    std::array<uint64_t, fc::kCount> ns{};
    std::array<uint32_t, fc::Totals::kThreads> thr{};
    std::array<uint64_t, fc::Totals::kThreads> tns{};
    for (int f = 0; f < 30; ++f) {
        ns.fill(0);
        ns[fc::Draw] = 6'000'000;                       // 6 ms/frame
        ns[fc::Core0] = f < 15 ? 2'000'000 : 0;         // 1 ms/frame average
        thr.fill(0);
        tns.fill(0);
        thr[0] = 0x01000000; tns[0] = 20'000'000;       // main 20 ms/frame
        thr[1] = 0x4DF9E6B0; tns[1] = f % 2 ? 3'000'000 : 0;  // 1.5 ms/frame
        thr[2] = 0x4D953348; tns[2] = 500'000;          // 0.5 ms/frame
        test::require(!w.full(), "window not full before 30 frames");
        w.add_frame(ns, thr, tns);
    }
    test::require(w.full() && w.frames == 30, "window full at 30 frames");
    const std::string r = w.report(3700);
    test::require(r.rfind("FRAME-COST-WIN swap=3700 frames=30", 0) == 0, "window header");
    test::require(r.find(" draw=6.00") != std::string::npos, "draw ms per frame");
    test::require(r.find(" c0=1.00") != std::string::npos, "core 0 averaged over the window");
    test::require(r.find(" thr=01000000:20.00,4DF9E6B0:1.50,4D953348:0.50") != std::string::npos,
                  "threads sorted by time, ms per frame");
    w.clear();
    test::require(w.frames == 0 && w.thread_ns.empty(), "clear");
}

// cshotspot NWIIU_GUEST_CENSUS: per-thread run_slice counts, per-frame averages
static void test_guest_census() {
    fc::GuestCensus g;
    for (int f = 0; f < 30; ++f) {
        g.add(0x01000000, {3'000'000, 40'000, 2, 5'000, 10, 20, 7'500'000, 1'250'000});
        g.add(0x4DEA5D30, {600'000, 9'000, 0, 300, 0, 4, 0, 500'000});
    }
    const std::string r = g.take(30);
    test::require(r == " gc=01000000:3000000/40000/2/5000/10/20/7.50/1.25,4DEA5D30:600000/9000/0/300/0/4/0.00/0.50",
                  "guest census per-frame averages, sorted by instructions");
    test::require(g.take(30).empty(), "guest census take resets");
}

// gx2lean NWIIU_HLE_CENSUS: per-import wall / draw, sorted by non-draw time
static void test_hle_census() {
    fc::HleCensus h;
    for (int f = 0; f < 10; ++f) {
        // replay: 3 ms wall of which 2 ms draw -> 1 ms non-draw
        h.add(0x01000000, 0x1000, "GX2CallDisplayList", 3'000'000, 2'000'000);
        // two state calls: 2 x 1 ms, no draw -> 2 ms non-draw
        h.add(0x01000000, 0x2000, "GX2SetShader", 1'000'000, 0);
        h.add(0x01000000, 0x2000, "GX2SetShader", 1'000'000, 0);
        // same import on another thread is its own row
        h.add(0x4DEA5D30, 0x2000, "GX2SetShader", 500'000, 0);
    }
    const std::string w = h.take_window(10);
    test::require(w == " hcw=GX2SetShader@0000:2.0/2.000/0.000,GX2CallDisplayList@0000:1.0/3.000/2.000,"
                       "GX2SetShader@5D30:1.0/0.500/0.000 hcwsum=5.500/2.000",
                  "hle census window: per frame, sorted by wall - draw");
    test::require(h.take_window(10) == " hcwsum=0.000/0.000", "hle census window resets");
    const std::string f = h.take_frame();
    test::require(f.rfind(" hc=GX2SetShader@0000:20.0/20.000/0.000,", 0) == 0 &&
                      f.find(" hcsum=55.000/20.000") != std::string::npos,
                  "hle census frame table is separate from the window table");
    test::require(h.take_frame() == " hcsum=0.000/0.000", "hle census frame resets");
}

// cshotspot NWIIU_HOSTPC_SAMPLE: window parse + histogram (unslid pcs, main flag)
static void test_hostpc() {
    namespace hp = nwii::runtime::hostpc;
    uint32_t a = 0, b = 0;
    test::require(hp::parse_window("3650-4050", a, b) && a == 3650 && b == 4050, "hostpc window");
    test::require(!hp::parse_window(nullptr, a, b) && !hp::parse_window("", a, b), "hostpc unset is off");
    test::require(!hp::parse_window("4050-3650", a, b) && !hp::parse_window("10", a, b) &&
                      !hp::parse_window("10-20x", a, b), "hostpc bad windows are off");
    hp::Samples s;
    s.pcs.assign(8, 0);
    s.threads.assign(8, 0);
    s.record(0x100004000, true, 0x01000000);
    s.record(0x100004000, true, 0x01000000);
    s.record(0x100004000, false);
    s.record(0x100008010, true, 0x1016E6D0);
    const auto h = s.histogram(0x4000);
    test::require(h.size() == 3, "hostpc histogram rows");
    test::require(h.at({0x100000000, 1, 0x01000000}) == 2 && h.at({0x100000000, 0, 0}) == 1 &&
                      h.at({0x100004010, 1, 0x1016E6D0}) == 1,
                  "hostpc histogram counts per unslid pc, thread flag and guest thread");
    for (int i = 0; i < 20; ++i) s.record(0x100009000, true);
    test::require(s.histogram(0).size() <= 5, "hostpc records stop at capacity");
}

int main() {
    test_window();
    test_hostpc();
    test_hle_census();
    test_guest_census();
    test::require(fc::frame_times_mode(nullptr) == 0, "unset NWIIU_FRAME_TIMES is off");
    test::require(fc::frame_times_mode("") == 0 && fc::frame_times_mode("0") == 0, "empty / 0 are off");
    test::require(fc::frame_times_mode("1") == 1, "1 = spikes + summary");
    test::require(fc::frame_times_mode("2") == 2, "2 = per-frame FT lines");
    test::require(fc::frame_times_mode("22") == 0 && fc::frame_times_mode("x") == 0, "other values are off");
    setenv("NWIIU_FRAME_COST", "1", 1);
    test::require(fc::on(), "NWIIU_FRAME_COST=1 enables the scopes");
    fc::add(fc::Texture, 2'500'000);
    fc::add(fc::Texture, 1'500'000);
    fc::add(fc::Pipeline, 10'000'000);
    const std::string a = fc::take_and_reset();
    test::require(a.find("tex=4.0ms/2") != std::string::npos, "texture time and count summed");
    test::require(a.find("pipe=10.0ms/1") != std::string::npos, "pipeline time and count");
    test::require(a.find("draw=0.0ms/0") != std::string::npos, "untouched categories report zero");
    const std::string b = fc::take_and_reset();
    test::require(b.find("tex=0.0ms/0") != std::string::npos, "take_and_reset clears the frame");
    {
        fc::Scope s(fc::FsRead);
    }
    const std::string c = fc::take_and_reset();
    test::require(c.find("fsread=") != std::string::npos && c.find("/1") != std::string::npos,
                  "a scope records one event");
    fc::add(fc::XlateMiss, 3'000'000);
    fc::add(fc::XlateDisk, 2'000'000);
    const std::string xm = fc::take_and_reset();
    test::require(xm.find("xmiss=3.0ms/1") != std::string::npos &&
                      xm.find("xdisk=2.0ms/1") != std::string::npos,
                  "xdisk is its own bucket next to xmiss");
    fc::add_slice(1, 0x10001000, 5'000'000);
    fc::add_slice(1, 0x10002000, 1'000'000);
    fc::add_slice(2, 0x10001000, 2'000'000);
    fc::add_slice(7, 0x10003000, 3'000'000);  // core >= 3: thread only
    const std::string d = fc::take_and_reset();
    test::require(d.find("c1=6.0ms/2") != std::string::npos, "core 1 slices summed");
    test::require(d.find("c2=2.0ms/1") != std::string::npos, "core 2 slice");
    test::require(d.find(" top=10001000:7.0,10003000:3.0,10002000:1.0") != std::string::npos,
                  "top guest threads by slice time");
    test::require(fc::take_and_reset().find("top=") == std::string::npos, "thread table reset");
    // NWIIU_IMPORT_CENSUS: call sites inside the range, counted per frame.
    uint32_t lo = 0, hi = 0;
    test::require(fc::parse_census_range("02119EC8-0211A038", lo, hi) && lo == 0x02119EC8 &&
                      hi == 0x0211A038,
                  "census range parses as hex lo-hi");
    test::require(!fc::parse_census_range("02119EC8", lo, hi) &&
                      !fc::parse_census_range("200-100", lo, hi) &&
                      !fc::parse_census_range("", lo, hi) && !fc::parse_census_range(nullptr, lo, hi) &&
                      !fc::parse_census_range("10-2x", lo, hi),
                  "malformed census ranges are rejected");
    test::require(fc::take_and_reset().find("census=") == std::string::npos,
                  "census off without NWIIU_IMPORT_CENSUS");
    fc::census_hit(0x1004);  // off: ignored
    fc::set_census_range(0x1000, 0x1FFF);
    fc::census_hit(0x1004);
    fc::census_hit(0x1004);
    fc::census_hit(0x1100);
    fc::census_hit(0x2000);  // outside
    fc::census_hit(0x0FFC);  // outside
    const std::string e = fc::take_and_reset();
    test::require(e.find(" census=00001004:2,00001100:1") != std::string::npos,
                  "census counts per call site in first-sight order");
    test::require(e.find("00002000") == std::string::npos && e.find("00000FFC") == std::string::npos,
                  "call sites outside the range are not counted");
    fc::census_hit(0x1100);
    const std::string f = fc::take_and_reset();
    test::require(f.find(" census=00001100:1") != std::string::npos && f.find("00001004") == std::string::npos,
                  "census resets per frame and skips idle sites");
    test::require(fc::take_and_reset().find("census=") == std::string::npos, "empty frame: no census");
    // NWIIU_PC_SAMPLE histogram: samples of the named target, top first.
    {
        uint32_t pc = 0x02119F20, lr = 0x02437CC0;
        fc::pc_sampler().publish(pc, lr, 0x4D89B1A0);
        fc::pc_sample_once();
        pc = 0x0211736C;
        fc::pc_sampler().publish(pc, lr, 0x4D89B1A0);
        fc::pc_sample_once();
        fc::pc_sample_once();
        fc::pc_sampler().clear();
        fc::pc_sample_once();  // no target: ignored
        const std::string g = fc::take_and_reset();
        test::require(g.find(" pcs=4D89B1A0:0211736C<02437CC0:2,4D89B1A0:02119F20<02437CC0:1") !=
                          std::string::npos,
                      "pc samples counted per (thread, pc), most frequent first");
        test::require(fc::take_and_reset().find("pcs=") == std::string::npos,
                      "pc histogram resets per frame");
        test::require(fc::pc_sample_top() == 8, "pcs= keeps the top 8 without NWIIU_PC_SAMPLE_TOP");
        for (uint32_t i = 0; i < 12; ++i) {
            pc = 0x02000000u + 4u * i;
            fc::pc_sampler().publish(pc, lr, 0x4D89B1A0);
            fc::pc_sample_once();
        }
        fc::pc_sampler().clear();
        const std::string h = fc::take_pc_samples(10);
        test::require(std::count(h.begin(), h.end(), '<') == 10, "explicit top bounds the rows");
        fc::pc_sample_target(pc, lr, 1);  // NWIIU_PC_SAMPLE unset: no-op
        test::require(fc::pc_sampler().target_count() == 0, "sampler stays off without the gate");
    }
    // Owned targets survive destruction of their publishing CPU variables.
    // A live worker also joins promptly even with a very long sample interval.
    {
        fc::PcSampler local;
        { uint32_t temporary = 0x12345678; local.publish(temporary, 7, 9); }
        local.sample_once();
        test::require(local.hist[{9, 0x12345678}].first == 1,
                      "sampler owns values rather than CPU pointers");
        local.clear();
        local.sample_once();
        test::require(local.hist[{9, 0x12345678}].first == 1,
                      "cleared targets receive no later samples");
        local.start(60000000);
    }
    {
        fc::PcSampler local;
        local.start(100);
        std::atomic<bool> ready{}, done{};
        std::thread publisher([&] {
            local.publish(0x11110000, 3, 11);
            ready.store(true);
            while (!done.load()) std::this_thread::yield();
            local.clear();
        });
        while (!ready.load()) std::this_thread::yield();
        local.publish(0x22220000, 4, 22);
        local.sample_once();
        {
            std::lock_guard lock(local.mutex);
            test::require(local.hist[{11, 0x11110000}].first != 0 &&
                              local.hist[{22, 0x22220000}].first != 0,
                          "concurrent host threads retain independent sample targets");
        }
        done.store(true);
        publisher.join();
        local.clear();
        test::require(local.target_count() == 0, "all publishing threads clear their targets");
    }
    try {
        fc::PcSampleScope scope{true};
        fc::pc_sampler().publish(123, 456, 789);
        throw 1;
    } catch (int) {}
    test::require(fc::pc_sampler().target_count() == 0,
                  "sample scope clears the target on exception unwind");
    const uint8_t x[4] = {1, 2, 3, 4}, y[4] = {1, 9, 3, 8}, z[6] = {1, 2, 3, 4, 5, 6};
    test::require(fc::count_byte_diffs(x, 4, x, 4) == 0, "identical buffers differ by 0");
    test::require(fc::count_byte_diffs(x, 4, y, 4) == 2, "two changed bytes counted");
    test::require(fc::count_byte_diffs(x, 4, z, 6) == 2, "size mismatch counts the tail");
    return 0;
}
