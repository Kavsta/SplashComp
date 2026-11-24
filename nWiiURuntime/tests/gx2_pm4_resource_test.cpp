// Raw PM4 display lists (GX2CopyDisplayList of a game-built buffer) carry
// uniform-block bindings as IT_SET_RESOURCE packets, exactly like Cemu's
// _GX2SubmitUniformBlock emits. The runtime must apply them to the GX2 state
// (NWIIU_DL_PATCH_SHADERS=1 path) so draws find their uniform blocks.
#include "runtime/cafe_runtime.h"
#include "runtime/executor.h"
#include "runtime/gx2_runtime.h"
#include "test_support.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace {
using nwii::runtime::CPUContext;
using nwii::runtime::CafeRuntime;
using nwii::runtime::ExecutionImage;
using nwii::runtime::Executor;

constexpr uint32_t kReturn = 0x02000000;
constexpr uint32_t kCopyImport = 0xC0006100;
constexpr uint32_t kList = 0x30000000;
constexpr uint32_t kData = 0x31000000;

void put(ExecutionImage& image, uint32_t address,
         const std::vector<uint32_t>& words) {
    for (size_t i = 0; i < words.size(); ++i) {
        image.memory.write32(address + static_cast<uint32_t>(i * 4), words[i],
                             0);
    }
}

// IT_SET_RESOURCE (0x6D): header, resource register offset, 7 dwords/block.
std::vector<uint32_t> set_resource(uint32_t reg, uint32_t address,
                                   uint32_t size) {
    return {(3u << 30) | (7u << 16) | (0x6Du << 8), reg, address, size - 1, 0,
            1, 0, 0, 0xC0000000};
}

void append(std::vector<uint32_t>& list, const std::vector<uint32_t>& more) {
    list.insert(list.end(), more.begin(), more.end());
}
}  // namespace

int main() {
    // The patched-shader-list path is opt-in and its flag is cached on first
    // use, so enable it before any runtime object exists.
    setenv("NWIIU_DL_PATCH_SHADERS", "1", 1);

    ExecutionImage image;
    constexpr std::array<uint8_t, 4> branch{0x48, 0, 0, 0};
    image.memory.map(kReturn, branch.size(), {true, false, true}, branch);
    image.memory.map(kList, 0x1000, {true, true, false});
    image.memory.map(kData, 0x1000, {true, true, false});
    image.imports.emplace(kCopyImport, nwii::runtime::ImportTarget{
                                           "gx2", "GX2CopyDisplayList"});

    std::vector<uint32_t> list;
    append(list, set_resource(0x250 + 0 * 7, kData + 0x100, 0x40));  // PS 0
    append(list, set_resource(0x250 + 9 * 7, kData + 0x200, 0x80));  // PS 9
    append(list, set_resource(0x7E0 + 2 * 7, kData + 0x300, 0x20));  // VS 2
    // A texture-resource packet (not a uniform block) must be ignored.
    append(list, set_resource(0x0, kData + 0x400, 0x10));
    put(image, kList, list);

    CafeRuntime runtime(image);
    Executor executor(image);
    runtime.register_imports(executor);
    const auto& state = runtime.gx2().state();
    test::require(!state.pixel_uniform_blocks[0].valid,
                  "no pixel block before the display list is copied");

    CPUContext copy;
    copy.pc = kCopyImport;
    copy.lr = kReturn;
    copy.gpr[3] = kList;
    copy.gpr[4] = static_cast<uint32_t>(list.size() * 4);
    executor.run(copy, 1);

    const auto& ps0 = state.pixel_uniform_blocks[0];
    test::require(ps0.valid && ps0.address == kData + 0x100 && ps0.size == 0x40,
                  "PM4 IT_SET_RESOURCE binds pixel uniform block 0");
    const auto& ps9 = state.pixel_uniform_blocks[9];
    test::require(ps9.valid && ps9.address == kData + 0x200 && ps9.size == 0x80,
                  "PM4 IT_SET_RESOURCE binds pixel uniform block 9");
    const auto& vs2 = state.vertex_uniform_blocks[2];
    test::require(vs2.valid && vs2.address == kData + 0x300 && vs2.size == 0x20,
                  "PM4 IT_SET_RESOURCE binds vertex uniform block 2");
    test::require(!state.pixel_uniform_blocks[1].valid &&
                      !state.vertex_uniform_blocks[0].valid,
                  "unrelated blocks and texture resources stay unbound");
    return 0;
}
