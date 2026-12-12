#include "runtime/dynamic_rpl.h"
#include "test_support.h"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using nwii::runtime::RplLoadLayout;
using nwii::runtime::RplLinkedModule;
using nwiiu::analyzer::Relocation;
using nwiiu::analyzer::RpxImage;
using nwiiu::analyzer::Section;
using nwiiu::analyzer::Symbol;

constexpr uint32_t kOldText = 0x02000000;
constexpr uint32_t kOldSyscall = 0x02001000;
constexpr uint32_t kOldData = 0x10000000;
constexpr uint32_t kOldBss = 0x10000100;
constexpr uint32_t kCodeBase = 0x00010000;
constexpr uint32_t kDataBase = 0x00200000;

RpxImage make_image() {
    namespace analyzer = nwiiu::analyzer;
    RpxImage image;
    image.entry_point = kOldText;
    image.sections.push_back(Section{});

    std::vector<uint8_t> text(16, 0xFF);
    text[4] = 0x48;
    text[5] = 0x00;
    text[6] = 0x00;
    text[7] = 0x01;
    image.sections.push_back(
        {1, ".text", analyzer::kShtProgbits,
         analyzer::kShfAlloc | analyzer::kShfExec, kOldText, 16, 16,
         0, 0, 4, 0, std::move(text)});
    image.sections.push_back(
        {2, ".rodata", analyzer::kShtProgbits,
         analyzer::kShfAlloc, kOldData, 8, 8, 0, 0, 4, 0,
         std::vector<uint8_t>(8)});
    image.sections.push_back(
        {3, ".bss", analyzer::kShtNobits,
         analyzer::kShfAlloc | analyzer::kShfWrite, kOldBss, 0, 8,
         0, 0, 4, 0, {}});
    image.sections.push_back(
        {4, ".syscall", analyzer::kShtProgbits,
         analyzer::kShfAlloc | analyzer::kShfExec, kOldSyscall, 8, 8,
         0, 0, 4, 0, std::vector<uint8_t>(8)});

    image.symbols.push_back({0, "$UNDEF", 0, 0, 0x11, 0, 0});
    image.symbols.push_back({1, "$DATA", kOldData, 0, 0x01, 0, 2});
    image.symbols.push_back({2, "$TEXT", kOldText, 0, 0x12, 0, 1});
    image.symbols.push_back({3, "optional_object", 0, 0, 0x21, 0, 0});

    image.relocations.push_back(
        {1, kOldText, analyzer::kRppcAddr32, 1, "$DATA", 0x100, kOldBss});
    image.relocations.push_back(
        {1, kOldText + 4, analyzer::kRppcRel24, 2, "$TEXT", 0x1000,
         kOldSyscall});
    image.relocations.push_back(
        {1, kOldText + 8, analyzer::kRppcAddr32, 0, "$UNDEF", 0, 0});
    image.relocations.push_back(
        {1, kOldText + 12, analyzer::kRppcAddr32, 3, "optional_object", 0,
         0});
    return image;
}

RplLoadLayout make_layout() {
    return {kCodeBase, 0x00120000, kDataBase, 0x00300000,
            0x00400000, 0x00500000, {}};
}

const nwii::runtime::RplMappedSegment& segment_at(
    const RplLinkedModule& module, uint32_t address) {
    const auto found = std::find_if(
        module.segments.begin(), module.segments.end(),
        [address](const auto& segment) { return segment.address == address; });
    if (found == module.segments.end()) {
        throw std::runtime_error("expected mapped RPL segment is missing");
    }
    return *found;
}

uint32_t read_be32(const std::vector<uint8_t>& data, size_t offset) {
    return static_cast<uint32_t>(data.at(offset)) << 24 |
           static_cast<uint32_t>(data.at(offset + 1)) << 16 |
           static_cast<uint32_t>(data.at(offset + 2)) << 8 |
           static_cast<uint32_t>(data.at(offset + 3));
}

void test_cross_section_anchors_and_undefined_zeros() {
    const RplLinkedModule linked = nwii::runtime::link_rpl_image(
        make_image(), "fixture", {}, make_layout());
    const auto& text = segment_at(linked, kCodeBase);
    const auto& syscall = segment_at(linked, kCodeBase + 0x1000);

    test::require(read_be32(text.initial_data, 0) == kDataBase + 0x100,
                  "$DATA addend resolves into the allocated .bss section");
    test::require(linked.branch_overrides.at(kCodeBase + 4) ==
                      kCodeBase + 0x1000 &&
                      syscall.permissions.executable,
                  "$TEXT branch resolves to executable .syscall across a gap");
    test::require(read_be32(text.initial_data, 8) == 0 &&
                      read_be32(text.initial_data, 12) == 0,
                  "the explicit null placeholder and unbound weak symbol resolve to zero");
}

void test_detached_target_and_unresolved_strong_symbol_are_rejected() {
    auto image = make_image();
    image.relocations[0].target_address = kOldData + 0x80;
    test::require_throws(
        [&] {
            (void)nwii::runtime::link_rpl_image(image, "gap", {},
                                                make_layout());
        },
        "outside its mapped segment sections",
        "local relocation targets in segment gaps are rejected");

    image = make_image();
    image.symbols[3].name = "required_object";
    image.symbols[3].info = 0x11;
    test::require_throws(
        [&] {
            (void)nwii::runtime::link_rpl_image(image, "unresolved", {},
                                                make_layout());
        },
        "target section is not mapped",
        "undefined strong symbols are not silently treated as null");
}

void test_compact_export_table_preserves_absolute_symbols() {
    namespace analyzer = nwiiu::analyzer;
    auto image = make_image();
    constexpr uint32_t kExports = 0xC0000000;
    constexpr uint32_t kAbsolute = 0x02475650;
    const std::vector<uint8_t> exports{
        0, 0, 0, 2, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 24,
        0, 0, 0, 0, 0, 0, 0, 33,
        'e', 'x', 't', 'e', 'r', 'n', 'a', 'l', 0, 'e', 'n', 't', 'r', 'y', 0,
    };
    image.sections.push_back(
        {5, ".fexports", analyzer::kShtRplExports,
         analyzer::kShfAlloc | analyzer::kShfExec, kExports,
         static_cast<uint32_t>(exports.size()), static_cast<uint32_t>(exports.size()),
         0, 0, 4, 0, exports});
    image.symbols.push_back({4, "external", kAbsolute, 0, 0x10, 0, 0xFFF1});
    image.relocations.push_back(
        {5, kExports + 8, analyzer::kRppcAddr32, 4, "external", 0, kAbsolute});
    image.relocations.push_back(
        {5, kExports + 16, analyzer::kRppcAddr32, 2, "$TEXT", 0, kOldText});
    const auto linked = nwii::runtime::link_rpl_image(
        image, "compact-exports", {}, make_layout());
    test::require(linked.exports.functions.at("external") == kAbsolute &&
                      linked.exports.functions.at("entry") == kCodeBase,
                  "WUT export table keeps absolute and rebases local addresses");
}
} // namespace

int main() {
    test_cross_section_anchors_and_undefined_zeros();
    test_detached_target_and_unresolved_strong_symbol_are_rejected();
    test_compact_export_table_preserves_absolute_symbols();
}
