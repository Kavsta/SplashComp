// pmharden: these tests use assert(); keep it live in Release (-DNDEBUG) builds.
#undef NDEBUG
#include "runtime/pad_script.h"
#include <cassert>
#include <cstdio>
using nwii::runtime::PadScript;
int main() {
    PadScript p;
    assert(p.add_line("100 A 6\n"));
    assert(!p.add_line("# comment\n"));
    assert(p.add_line("200 LSU+LSR 10\n"));
    assert(p.add_line("205 A+LSL 10\n"));
    assert(p.buttons(99) == 0 && p.buttons(100) == 0x8000 && p.buttons(105) == 0x8000 && p.buttons(106) == 0);
    // stick bits never leak into the VPAD button word
    assert(p.buttons(200) == 0);
    float lx, ly, rx, ry;
    PadScript::sticks(p.mask(200), lx, ly, rx, ry);
    assert(lx == 1.f && ly == 1.f && rx == 0.f && ry == 0.f);
    // overlapping LSR (200-209) and LSL (205-214) cancel on x
    PadScript::sticks(p.mask(207), lx, ly, rx, ry);
    assert(lx == 0.f && ly == 1.f);
    assert(p.buttons(207) == 0x8000);
    PadScript::sticks(p.mask(212), lx, ly, rx, ry);
    assert(lx == -1.f && ly == 0.f);
    PadScript::sticks(p.mask(300), lx, ly, rx, ry);
    assert(lx == 0.f && ly == 0.f);
    std::puts("pad_script_test ok");
    return 0;
}
