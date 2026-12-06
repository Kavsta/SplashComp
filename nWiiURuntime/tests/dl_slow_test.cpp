// hitch2: NWIIU_DL_SLOW pure logic (threshold parse, top-3, line format).
#include "runtime/dl_slow.h"

#include <cstdio>
#include <string>
#include <vector>

namespace ds = nwii::runtime::dlslow;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

int main() {
    CHECK(ds::parse_threshold_ms(nullptr) < 0);
    CHECK(ds::parse_threshold_ms("") < 0);
    CHECK(ds::parse_threshold_ms("abc") < 0);
    CHECK(ds::parse_threshold_ms("-1") < 0);
    CHECK(ds::parse_threshold_ms("0") == 0.0);
    CHECK(ds::parse_threshold_ms("6.5") == 6.5);

    ds::TopN t;
    t.add({100, 90, 1, 2});
    t.add({300, 10, 2, 3});
    t.add({200, 200, 3, 2});
    t.add({50, 50, 4, 2});   // below the third: dropped
    t.add({250, 1, 5, 3});   // inserted second
    CHECK(t.top[0].wall_ns == 300 && t.top[0].index == 2);
    CHECK(t.top[1].wall_ns == 250 && t.top[1].index == 5);
    CHECK(t.top[2].wall_ns == 200 && t.top[2].index == 3);

    const std::vector<std::string> names{"GX2SetVertexShader", "GX2DrawIndexedEx",
                                         "GX2SetPixelTexture"};
    ds::Line l;
    l.swap = 3840; l.list = 0x1000; l.cmds = 1600;
    l.wall_ns = 22500000; l.cpu_ns = 4200000; l.pre_ns = 1000; l.write_ns = 2000000;
    const std::string s = ds::format(l, t, names);
    CHECK(s.find("DL-SLOW swap=3840 list=00001000 cmds=1600 wall=22.500 cpu=4.200") == 0);
    CHECK(s.find("maxcmd=GX2SetPixelTexture:2:0.000") != std::string::npos);
    CHECK(s.find("top=GX2SetPixelTexture:2:0.000:0.000,GX2SetPixelTexture:5:0.000:0.000,"
                 "GX2DrawIndexedEx:3:0.000:0.000") != std::string::npos);
    // empty top and an unknown command id
    ds::TopN e;
    CHECK(ds::format(l, e, names).find("maxcmd=none top=") != std::string::npos);
    ds::TopN u;
    u.add({5000000, 0, 7, 99});
    CHECK(ds::format(l, u, names).find("maxcmd=?:7:5.000") != std::string::npos);
    if (g_fail == 0) std::printf("dl_slow_test OK\n");
    return g_fail == 0 ? 0 : 1;
}
