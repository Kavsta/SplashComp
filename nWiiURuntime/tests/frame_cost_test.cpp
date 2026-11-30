// pmspike: NWIIU_FRAME_COST accumulator (frame_cost.h), synthetic timings.
#include "runtime/frame_cost.h"
#include "test_support.h"

#include <algorithm>
#include <cstdlib>
#include <string>

namespace fc = nwii::runtime::framecost;

int main() {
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
        fc::pc_sampler().thread = 0x4D89B1A0;
        fc::pc_sampler().lr = &lr;
        fc::pc_sampler().pc = &pc;
        fc::pc_sample_once();
        pc = 0x0211736C;
        fc::pc_sample_once();
        fc::pc_sample_once();
        fc::pc_sampler().pc = nullptr;
        fc::pc_sample_once();  // no target: ignored
        const std::string g = fc::take_and_reset();
        test::require(g.find(" pcs=4D89B1A0:0211736C<02437CC0:2,4D89B1A0:02119F20<02437CC0:1") !=
                          std::string::npos,
                      "pc samples counted per (thread, pc), most frequent first");
        test::require(fc::take_and_reset().find("pcs=") == std::string::npos,
                      "pc histogram resets per frame");
        test::require(fc::pc_sample_top() == 8, "pcs= keeps the top 8 without NWIIU_PC_SAMPLE_TOP");
        fc::pc_sampler().pc = &pc;
        for (uint32_t i = 0; i < 12; ++i) {
            pc = 0x02000000u + 4u * i;
            fc::pc_sample_once();
        }
        fc::pc_sampler().pc = nullptr;
        const std::string h = fc::take_pc_samples(10);
        test::require(std::count(h.begin(), h.end(), '<') == 10, "explicit top bounds the rows");
        fc::pc_sample_target(&pc, &lr, 1);  // NWIIU_PC_SAMPLE unset: no-op
        test::require(fc::pc_sampler().pc.load() == nullptr, "sampler stays off without the gate");
    }
    const uint8_t x[4] = {1, 2, 3, 4}, y[4] = {1, 9, 3, 8}, z[6] = {1, 2, 3, 4, 5, 6};
    test::require(fc::count_byte_diffs(x, 4, x, 4) == 0, "identical buffers differ by 0");
    test::require(fc::count_byte_diffs(x, 4, y, 4) == 2, "two changed bytes counted");
    test::require(fc::count_byte_diffs(x, 4, z, 6) == 2, "size mismatch counts the tail");
    return 0;
}
