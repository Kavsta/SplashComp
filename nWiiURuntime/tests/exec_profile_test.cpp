// pmharden: these tests use assert(); keep it live in Release (-DNDEBUG) builds.
#undef NDEBUG
// wwhd2 NWIIU_EXEC_PROFILE: per-PC dispatch counts and the file format that
// `nwiiu-recompile --only-functions` reads. Synthetic addresses only.
#include "runtime/exec_profile.h"
#include "test_support.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {
using nwii::runtime::execprofile::ExecProfile;

std::string read_text(const std::filesystem::path& path) {
    std::ifstream input(path);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void test_counts_and_entries() {
    ExecProfile p;
    p.hit(0x02000010u);
    p.hit(0x02000010u);
    p.hit(0x0200FFFCu);
    p.hit(0x02010000u);  // next page
    p.hit(0x01FFFFFCu);  // previous page
    test::require(p.count(0x02000010u) == 2 && p.count(0x0200FFFCu) == 1 &&
                      p.count(0x02010000u) == 1 && p.count(0x02000014u) == 0 &&
                      p.count(0x10000000u) == 0 && p.hits() == 5,
                  "per-PC counts across pages; untouched pages read 0");
    const auto e = p.entries();
    test::require(e.size() == 4 && e[0].first == 0x01FFFFFCu && e[1].first == 0x02000010u &&
                      e[1].second == 2 && e[3].first == 0x02010000u,
                  "entries ascending by PC, zero counts left out");
}

void test_write_format() {
    ExecProfile p;
    p.hit(0x02000004u);
    p.hit(0x0200000Cu);
    p.hit(0x0200000Cu);
    const auto path = std::filesystem::temp_directory_path() / "nwiiu_exec_profile_test.txt";
    test::require(p.write(path), "profile written");
    test::require(read_text(path) == "02000004 1\n0200000C 2\n",
                  "\"PC COUNT\" lines, hex PC, decimal count");
    test::require(!std::filesystem::exists(path.string() + ".tmp"), "no temporary left behind");
    std::filesystem::remove(path);
}

void test_periodic_write_waits_for_the_clock() {
    ExecProfile p;
    const auto path = std::filesystem::temp_directory_path() / "nwiiu_exec_profile_period.txt";
    std::filesystem::remove(path);
    p.hit(0x02000000u);
    p.maybe_write(path, std::chrono::seconds(0));
    test::require(!std::filesystem::exists(path), "the clock is only read every ~1M hits");
    for (uint32_t i = 1; i < 0x100000u; ++i) p.hit(0x02000000u);
    p.maybe_write(path, std::chrono::seconds(0));
    test::require(std::filesystem::exists(path), "written once the hit count reaches the check");
    std::filesystem::remove(path);
}
}  // namespace

int main() {
    test_counts_and_entries();
    test_write_format();
    test_periodic_write_waits_for_the_clock();
    return 0;
}
