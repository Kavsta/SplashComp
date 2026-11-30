// pmspike: NWIIU_FRAME_COST accumulator (frame_cost.h), synthetic timings.
#include "runtime/frame_cost.h"
#include "test_support.h"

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
    const uint8_t x[4] = {1, 2, 3, 4}, y[4] = {1, 9, 3, 8}, z[6] = {1, 2, 3, 4, 5, 6};
    test::require(fc::count_byte_diffs(x, 4, x, 4) == 0, "identical buffers differ by 0");
    test::require(fc::count_byte_diffs(x, 4, y, 4) == 2, "two changed bytes counted");
    test::require(fc::count_byte_diffs(x, 4, z, 6) == 2, "size mismatch counts the tail");
    return 0;
}
