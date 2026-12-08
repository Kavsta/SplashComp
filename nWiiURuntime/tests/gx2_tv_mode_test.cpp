// wwhd3 NWIIU_TV_SCAN_MODE parse (GX2GetSystemTVScanMode value).
#undef NDEBUG
#include "runtime/gx2_tv_mode.h"
#include <cassert>
#include <cstdio>
using nwii::runtime::tv_scan_mode_from;
int main() {
    assert(tv_scan_mode_from(nullptr) == 3 && tv_scan_mode_from("") == 3);  // legacy answer
    assert(tv_scan_mode_from("480p") == 3 && tv_scan_mode_from("720p") == 4);
    assert(tv_scan_mode_from("1080i") == 6 && tv_scan_mode_from("1080p") == 7);
    assert(tv_scan_mode_from("7") == 7 && tv_scan_mode_from("0") == 0 && tv_scan_mode_from("4") == 4);
    assert(tv_scan_mode_from("5") == 3);   // reserved value
    assert(tv_scan_mode_from("8") == 3 && tv_scan_mode_from("1080") == 3 && tv_scan_mode_from("x") == 3);
    std::puts("gx2_tv_mode_test ok");
    return 0;
}
