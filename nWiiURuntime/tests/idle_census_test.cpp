// csperf: NWIIU_IDLE_WAIT_CENSUS accumulator (idle_census.h), synthetic data.
#include "runtime/idle_census.h"
#include "test_support.h"

#include <string>

namespace ic = nwii::runtime::idlecensus;

int main() {
    test::require(ic::enabled("1") && !ic::enabled(nullptr) && !ic::enabled("0") && !ic::enabled("11"),
                  "census switch is exactly 1");
    ic::Census c;
    c.jump(3'000'000);
    c.add('s', 0x10001000, 0x02119EC8, 3'000'000);
    c.add('b', 0x10002000, 0x10ABCDE0, 3'000'000);
    c.jump(1'000'000);
    c.add('s', 0x10003000, 0x0200FF00, 1'000'000);
    c.add('s', 0x10001000, 0x02119EC8, 2'000'000);
    test::require(c.jumps() == 2 && c.total_ns() == 4'000'000, "jumps and total counted");
    const std::string r = c.report(8);
    test::require(r.rfind("IDLE-WAIT total_ms=4.0 jumps=2", 0) == 0, "report header");
    test::require(r.find(" s:10001000@02119EC8=5.0/2") != std::string::npos, "sleeper key summed");
    test::require(r.find("s:10001000") < r.find("b:10002000") &&
                      r.find("b:10002000") < r.find("s:10003000"),
                  "rows sorted by time");
    test::require(c.report(1).find("b:") == std::string::npos, "top limits the rows");
    c.clear();
    test::require(c.jumps() == 0 && c.report(4) == "IDLE-WAIT total_ms=0.0 jumps=0", "clear resets");
    return 0;
}
