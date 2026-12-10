#include "runtime/title_config.h"
#include <cstdio>
#include <cstdlib>
#include "runtime/gx2_lean.h"
#include <iterator>
#include "runtime/env_cache.h"
#include "runtime/env_parse.h"
#include "runtime/gx2_scan_convert.h"
#include "runtime/tex_preload.h"
#include "runtime/flightrec.h"
#include "runtime/gx2_runtime.h"
#include "runtime/gx2_sampler_init.h"
#include "runtime/gx2_depth_array.h"
#include "runtime/gx2_poly_offset.h"
#include "runtime/render_thread.h"
#include "runtime/display_list_retire.h"
#include "runtime/dl_slow.h"
#include <time.h>
#include "runtime/env_profile.h"
#include "runtime/load_overlay.h"
#include "runtime/gx2_state_regs.h"

#include "runtime/cafe_abi.h"
#include "runtime/cafe_runtime.h"
#include "runtime/execution_image.h"
#include "runtime/latte_surface.h"
#include "runtime/latte_tiling.h"
#include "runtime/memory.h"
#include "runtime/latte_shader.h"
#include "runtime/pm4_shader.h"
#include "runtime/gx2_tv_mode.h"
#include "runtime/machine.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <limits>
#include <array>
#include <map>
#include <unordered_map>
#include <optional>
#include <set>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
#include <cmath>
#include <chrono>
#include <thread>


namespace {
// Set as the first statement of nwiiu_apply_env_profile(), before the profile
// is applied: was NWIIU_DL_ARENA_FAST in the launch environment?
bool g_dl_arena_env_preset = false;
// NWIIU_POLYOFS_LOG=1 (diagnostic): print each distinct polygon-offset call /
// enable triple once (we do not apply GX2 polygon offset; pm-silhouette check).
bool polyofs_log_on() {
    static const bool on = [] {
        const char* v = std::getenv("NWIIU_POLYOFS_LOG");
        return v != nullptr && v[0] == '1';
    }();
    return on;
}
void polyofs_log(const char* what, const std::vector<double>& values) {
    static std::mutex m;
    static std::set<std::string> seen;
    std::string line = std::string("POLYOFS ") + what;
    for (const double v : values) {
        char b[32];
        std::snprintf(b, sizeof b, " %g", v);
        line += b;
    }
    std::lock_guard lock(m);
    if (seen.size() < 64 && seen.insert(line).second) std::fprintf(stderr, "%s\n", line.c_str());
}
// NWIIU_ALPHA_LOG_FROM=<draw_count> (diagnostic): trace alpha-test setters and
// PS binds for 1500 draws from there (pm-silhouette: pre-pass alpha state).
bool alpha_log_window(uint64_t draws) {
    static const uint64_t from = [] {
        const char* v = std::getenv("NWIIU_ALPHA_LOG_FROM");
        return v != nullptr ? std::strtoull(v, nullptr, 10) : ~0ull;
    }();
    return draws >= from && draws < from + 1500;
}
}  // namespace

namespace nwii::runtime {
void register_h264_decoder(CafeRuntime& runtime, Machine*& machine);
namespace {
constexpr uint32_t kDefaultCommandBufferSize = 0x400000;
constexpr uint32_t kMinimumCommandBufferSize = 0x2000;
constexpr uint32_t kDisplayListCommandTokenSize = 4;
// Cafe PPC spills begin after the stack linkage words.
constexpr uint32_t kCafeStackArgumentsOffset = 8;
constexpr uint32_t kDisplayListReplayScratch = 0x50000000;
constexpr uint32_t kDisplayListReplayScratchSize = 0x10000000;
constexpr uint32_t kDefaultAppIoStackSize = 0x1000;
constexpr uint32_t kContextStateSize = 0xA100;
constexpr uint32_t kColorBufferSize = 0x9C;
constexpr uint32_t kTextureSize = 0x9C;
constexpr uint32_t kCopySurfaceDescriptorSize = 0x74;
// The renderer's shared surface reader also reads the component map at +0x84.
constexpr uint32_t kCopySurfaceReplayStride = 0x90;
constexpr uint32_t kDepthBufferSize = 0xAC;
constexpr uint32_t kContextProfilingOffset = 0x9800;
constexpr uint32_t kContextDisplayListSizeOffset = 0x9804;
constexpr uint32_t kContextDisplayListOffset = 0x9E00;
struct LatteColorFormat {
    uint32_t register_format;
    uint32_t bytes_per_element;
    uint32_t source_format;
};

std::optional<LatteColorFormat> color_format(uint32_t format) {
    switch (format & 0x3Fu) {
    case 0x01: return LatteColorFormat{1, 1, 1};
    case 0x02: return LatteColorFormat{2, 1, 1};
    case 0x05: return LatteColorFormat{5, 2, 0};
    case 0x06: return LatteColorFormat{6, 2, 1};
    case 0x07: return LatteColorFormat{7, 2, 1};
    case 0x08: return LatteColorFormat{8, 2, 1};
    case 0x0A: return LatteColorFormat{10, 2, 1};
    case 0x0B: return LatteColorFormat{11, 2, 1};
    case 0x0C: return LatteColorFormat{12, 2, 1};
    case 0x0D: return LatteColorFormat{13, 4, 0};
    case 0x0E: return LatteColorFormat{14, 4, 0};
    case 0x0F: return LatteColorFormat{15, 4, 0};
    case 0x10: return LatteColorFormat{16, 4, 1};
    case 0x11: return LatteColorFormat{17, 4, 0};
    case 0x16: return LatteColorFormat{22, 4, 1};
    case 0x19: return LatteColorFormat{27, 4, 1};
    case 0x1A: return LatteColorFormat{26, 4, 1};
    case 0x1B: return LatteColorFormat{25, 4, 1};
    case 0x1C: return LatteColorFormat{28, 8, 0};
    case 0x1D: return LatteColorFormat{29, 8, 0};
    case 0x1E: return LatteColorFormat{30, 8, 0};
    case 0x1F: return LatteColorFormat{31, 8, 0};
    case 0x20: return LatteColorFormat{32, 8, 1};
    case 0x22: return LatteColorFormat{34, 16, 0};
    case 0x23: return LatteColorFormat{35, 16, 0};
    default: return std::nullopt;
    }
}

bool supported_surface_mode(uint32_t mode) {
    return mode == 1 || mode == 2 || mode == 4 || mode == 16;
}

// pmgrain: shared addrlib element order (runtime/latte_tiling.h).
uint32_t surface_pixel_offset(uint32_t x, uint32_t y, uint32_t pitch,
                              uint32_t mode, uint32_t swizzle,
                              uint32_t bytes_per_element) {
    return latte::tile_legacy()
               ? latte::legacy_copy_offset(x, y, pitch, mode, swizzle,
                                           bytes_per_element)
               : latte::tiled_offset(x, y, pitch, mode, swizzle,
                                     bytes_per_element);
}

std::string surface_error_reason(const char* service,
                                 const LatteSurfaceError& error) {
    return std::string{"unsupported GX2 surface layout: service="} + service +
           " mode=" + std::to_string(error.mode) +
           " format=" + std::to_string(error.format) +
           " buffering=" + std::to_string(error.buffering) +
           " error=" + std::to_string(static_cast<unsigned>(error.code));
}
uint32_t read_be32(const GuestMemory& memory, uint32_t address, uint32_t pc) {
    try {
        return memory.read32(address, pc);
    } catch (const GuestFault&) {
        // A word may span separate valid mappings that the scalar word API
        // rejects. Preserve the original byte-wise behavior and fault location.
        return (static_cast<uint32_t>(memory.read8(address, pc)) << 24) |
               (static_cast<uint32_t>(memory.read8(address + 1, pc)) << 16) |
               (static_cast<uint32_t>(memory.read8(address + 2, pc)) << 8) |
               memory.read8(address + 3, pc);
    }
}

// csrender stage 2b: guest memory with by-value descriptor copies on top. A
// read entirely inside a copied descriptor is served from the copy; every
// other access (images, writes) goes to guest memory.
class DescriptorOverlayMemory {
public:
    DescriptorOverlayMemory(GuestMemory& live,
                            const std::array<Gx2DescriptorCopy, 2>& copies)
        : live_(live), copies_(copies) {}
    const Gx2DescriptorCopy* find(uint32_t address, uint32_t size) const {
        for (const auto& copy : copies_)
            if (copy.covers(address, size)) return &copy;
        return nullptr;
    }
    void validate_range(uint32_t address, uint32_t size, uint32_t pc,
                        MemoryAccess access) const {
        if (access == MemoryAccess::read && find(address, size) != nullptr) return;
        live_.validate_range(address, size, pc, access);
    }
    uint8_t read8(uint32_t address, uint32_t pc) const {
        if (const auto* copy = find(address, 1))
            return copy->bytes[address - copy->address];
        return live_.read8(address, pc);
    }
    uint32_t read32(uint32_t address, uint32_t pc) const {
        if (const auto* copy = find(address, 4)) return copy->be32(address);
        return live_.read32(address, pc);
    }
    void read_bytes(uint32_t address, std::span<uint8_t> output, uint32_t pc) const {
        live_.read_bytes(address, output, pc);
    }
    void write_bytes(uint32_t address, std::span<const uint8_t> input, uint32_t pc) {
        live_.write_bytes(address, input, pc);
    }
    void fill(uint32_t address, uint32_t size, std::span<const uint8_t> pattern,
              uint32_t pc) {
        live_.fill(address, size, pattern, pc);
    }
    template <class Fn>
    bool visit_bytes(uint32_t address, uint64_t size, uint32_t pc, Fn&& fn) const {
        return live_.visit_bytes(address, size, pc, static_cast<Fn&&>(fn));
    }

private:
    GuestMemory& live_;
    const std::array<Gx2DescriptorCopy, 2>& copies_;
};
uint32_t read_be32(const DescriptorOverlayMemory& memory, uint32_t address,
                   uint32_t pc) {
    return memory.read32(address, pc);
}

uint8_t unorm8(uint32_t bits) {
    const float value = std::bit_cast<float>(bits);
    if (!std::isfinite(value)) {
        return 0;
    }
    return static_cast<uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f +
                                0.5f);
}

template <class Memory>
void clear_color_surface(Memory& memory, uint32_t descriptor,
                         const std::array<uint32_t, 4>& color, uint32_t pc) {
    memory.validate_range(descriptor, kColorBufferSize, pc,
                          MemoryAccess::read);
    const uint32_t format = read_be32(memory, descriptor + 0x14, pc);
    const uint32_t format_id = format & 0x3Fu;
    const uint32_t image_size = read_be32(memory, descriptor + 0x20, pc);
    const uint32_t image = read_be32(memory, descriptor + 0x24, pc);
    const bool is_float_r32 = format == 0x80Eu;
    if (image == 0 || image_size == 0) {
        return;
    }
    const bool zero = color[0] == 0 && color[1] == 0 && color[2] == 0 &&
                      color[3] == 0;
    if (zero) {
        // A zero clear has the same all-zero byte representation across GX2
        // formats, including the formats that this CPU fallback cannot pack.
        memory.fill(image, image_size, std::array<uint8_t, 1>{0}, pc);
    } else if (is_float_r32) {
        // WUT GX2_SURFACE_FORMAT_FLOAT_R32 (0x80E) is a one-channel 32-bit
        // float target. The clear value for its R channel is the first GX2
        // color argument; store that guest word in big-endian byte order.
        const std::array<uint8_t, 4> pixel{
            static_cast<uint8_t>(color[0] >> 24),
            static_cast<uint8_t>(color[0] >> 16),
            static_cast<uint8_t>(color[0] >> 8),
            static_cast<uint8_t>(color[0])};
        memory.fill(image, image_size, pixel, pc);
    } else if (format_id == 0x01) {
        // GX2_SURFACE_FORMAT_UNORM_R8 stores only the red channel per pixel.
        memory.fill(image, image_size,
                    std::array<uint8_t, 1>{unorm8(color[0])}, pc);
    } else if (format_id == 0x07) {
        // GX2 two-channel 8-bit surfaces store the red and green values.
        memory.fill(image, image_size,
                    std::array<uint8_t, 2>{unorm8(color[0]),
                                           unorm8(color[1])},
                    pc);
    } else if (format_id == 0x16 || format_id == 0x19 ||
               format_id == 0x1A) {
        std::array<uint8_t, 4> pixel{
            unorm8(color[0]), unorm8(color[1]), unorm8(color[2]),
            unorm8(color[3])};
        if (format_id == 0x19) {
            std::swap(pixel[0], pixel[2]);
        }
        memory.fill(image, image_size, pixel, pc);
    } else {
        static int logged = 0;
        if (logged++ < 8) {
            std::fprintf(stderr,
                         "GX2ClearColor skipped: desc=%08X format=%08X "
                         "image=%08X size=%08X\n",
                         descriptor, format, image, image_size);
        }
        return;
    }
}
template <std::size_t Count>
void set_uniform_registers(GuestMemory& memory, uint32_t offset, uint32_t count,
                           uint32_t data, uint32_t pc,
                           std::array<uint32_t, Count>& registers,
                           bool& valid) {
    if ((offset >> 16) != 0 || offset > registers.size() ||
        count > registers.size() - offset ||
        count > std::numeric_limits<uint32_t>::max() / 4) {
        throw GuestFault("invalid GX2 uniform register range", data,
                         count * 4, pc, MemoryAccess::read);
    }
    memory.validate_range(data, count * 4, pc, MemoryAccess::read);
    if (const auto* source = memory.checked_span(
            data, count * 4, pc, MemoryAccess::read)) {
        // The whole source range is already validated. Decode consecutive
        // words directly so each uniform need not repeat memory dispatch.
        for (uint32_t index = 0; index < count; ++index) {
            uint32_t raw;
            std::memcpy(&raw, source + index * 4, sizeof(raw));
            registers[offset + index] = NWII_BSWAP32(raw);
        }
    } else {
        for (uint32_t index = 0; index < count; ++index)
            registers[offset + index] =
                read_be32(memory, data + index * 4, pc);
    }
    valid = true;
}
void bind_uniform_block(
    GuestMemory& memory, uint32_t index, uint32_t size, uint32_t address,
    uint32_t pc,
    std::array<Gx2UniformBlockState, 16>& blocks) {
    if (index >= blocks.size()) {
        throw GuestFault("invalid GX2 uniform block", address, size, pc,
                         MemoryAccess::read);
    }
    if (size == 0) {
        // Twilight Princess HD unbinds a slot with (location, 0, NULL); on
        // hardware this only writes the resource registers (as Cemu).
        blocks[index] = {};
        return;
    }
    memory.validate_range(address, size, pc, MemoryAccess::read);
    blocks[index] = {true, address, size};
}

template <std::size_t Count>
void bind_texture(GuestMemory& memory, uint32_t descriptor, uint32_t unit,
                  uint32_t pc,
                  std::array<uint32_t, Count>& addresses) {
    if (unit >= addresses.size()) {
        throw GuestFault("invalid GX2 texture unit", unit, 4, pc,
                         MemoryAccess::read);
    }
    if (descriptor != 0) {
        memory.validate_range(descriptor, kTextureSize, pc,
                              MemoryAccess::read);
    }
    addresses[unit] = descriptor;
}
void bind_attrib_buffer(GuestMemory& memory, uint32_t index, uint32_t size,
                        uint32_t stride, uint32_t address, uint32_t pc,
                        std::array<Gx2AttribBufferState, 16>& buffers) {
    if (index >= buffers.size()) {
        throw GuestFault("invalid GX2 attribute buffer", address, size, pc,
                         MemoryAccess::read);
    }
    if (size == 0) {
        // Twilight Princess HD clears a slot with (index, 0, stride, NULL);
        // like an empty uniform block this only writes registers (Cemu).
        buffers[index] = {};
        return;
    }
    memory.validate_range(address, size, pc, MemoryAccess::read);
    buffers[index] = {true, address, size, stride};
}
void bind_shader(GuestMemory& memory, uint32_t address, uint32_t bytes,
                  uint32_t pc, uint32_t& binding) {
    memory.validate_range(address, bytes, pc, MemoryAccess::read);
    binding = address;
}
void write_be16(GuestMemory& memory, uint32_t address, uint16_t value,
                uint32_t pc) {
    memory.write8(address, static_cast<uint8_t>(value >> 8), pc);
    memory.write8(address + 1, static_cast<uint8_t>(value), pc);
}
void write_be32(GuestMemory& memory, uint32_t address, uint32_t value,
                uint32_t pc) {
    memory.write8(address, static_cast<uint8_t>(value >> 24), pc);
    memory.write8(address + 1, static_cast<uint8_t>(value >> 16), pc);
    memory.write8(address + 2, static_cast<uint8_t>(value >> 8), pc);
    memory.write8(address + 3, static_cast<uint8_t>(value), pc);
}
void write_le32(GuestMemory& memory, uint32_t address, uint32_t value,
                uint32_t pc) {
    memory.write8(address, static_cast<uint8_t>(value), pc);
    memory.write8(address + 1, static_cast<uint8_t>(value >> 8), pc);
    memory.write8(address + 2, static_cast<uint8_t>(value >> 16), pc);
    memory.write8(address + 3, static_cast<uint8_t>(value >> 24), pc);
}
void clear_range(GuestMemory& memory, uint32_t address, uint32_t size,
                 uint32_t pc) {
    for (uint32_t offset = 0; offset < size; ++offset) {
        memory.write8(address + offset, 0, pc);
    }
}
// tphd-gx2 NWIIU_EABI_STACK_ARGS: the 9th and later integer arguments of an
// import are read where the Cafe (PPC EABI) caller stores them, r1+8, r1+12,
// ... Every call site of GX2SetDepthStencilControl, GX2SetPolygonControl and
// GX2CopySurfaceEx in Twilight Princess HD, Color Splash and Wind Waker HD
// stores them there (stw rN, 8..24(r1) before the bl); FSReadFileWithPos
// already reads its 9th argument at r1+8. Default on since upstream 203ec86
// made r1+8 unconditional; NWIIU_EABI_STACK_ARGS=0 keeps the legacy r1+40
// slots (the caller's locals: the front stencil fail op, the four back-face
// stencil ops and the point/line polygon-offset enable), for a title whose
// shipped pipeline list still carries those raster keys. Value = byte offset
// of argument 9.
uint32_t parse_stack_arg_offset(const char* value) {
    return value != nullptr && value[0] == '0' ? 40u : kCafeStackArgumentsOffset;
}

template <size_t Count>
std::array<uint32_t, Count> integer_arguments(const CPUContext& cpu,
                                              GuestMemory& memory,
                                              uint32_t stack_offset = kCafeStackArgumentsOffset) {
    std::array<uint32_t, Count> args{};
    constexpr size_t register_count = Count < 8 ? Count : 8;
    for (size_t index = 0; index < register_count; ++index) {
        args[index] = cpu.gpr[3 + index];
    }
    if constexpr (Count > 8) {
        constexpr uint32_t stack_bytes = (Count - 8) * sizeof(uint32_t);
        const auto stack_address =
            static_cast<uint64_t>(cpu.gpr[1]) + stack_offset;
        if (stack_address + stack_bytes > 0x100000000ull) {
            throw GuestFault("invalid Cafe stack argument area", cpu.gpr[1],
                             stack_bytes, cpu.pc, MemoryAccess::read);
        }
        memory.validate_range(static_cast<uint32_t>(stack_address), stack_bytes,
                              cpu.pc, MemoryAccess::read);
        for (size_t index = 8; index < Count; ++index) {
            args[index] = read_be32(
                memory,
                static_cast<uint32_t>(stack_address + (index - 8) * 4),
                cpu.pc);
        }
    }
    return args;
}
template <size_t Count>
std::array<uint32_t, Count> float_arguments(const CPUContext& cpu) {
    std::array<uint32_t, Count> args{};
    for (size_t index = 0; index < Count; ++index) {
        const auto value = std::bit_cast<double>(cpu.fpr[1 + index][0]);
        args[index] = std::bit_cast<uint32_t>(static_cast<float>(value));
    }
    return args;
}
void apply_default_state(Gx2State& state) {
    state.depth_stencil =
        {true, {1, 1, 1, 0, 0, 7, 2, 2, 2, 7, 2, 2, 2}};
    state.stencil_mask = {true, {0xFF, 0xFF, 1, 0xFF, 0xFF, 1}};
    state.polygon_control = {true, {0, 0, 0, 0, 2, 2, 0, 0, 0}};
    state.color_control = {true, {0xCC, 0, 0, 1}};
    for (uint32_t target = 0; target < state.blend_controls.size(); ++target) {
        state.blend_controls[target] =
            {true, {target, 4, 5, 0, 1, 4, 5, 0}};
    }
    state.blend_constant = {true, {0, 0, 0, 0}};
    state.alpha_test = {true, {0, 1, 0}};
    state.target_channel_masks =
        {true, {0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF, 0xF}};
    state.alpha_to_mask = {true, {0, 0}};
    state.default_state_initialized = true;
}

// Source: Decaf gx2_fetchshader.cpp GX2CalcFetchShaderSizeEx, NoTessellation
// path (the only fetch-shader type the WWHD title-screen trace reaches).
// Latte instruction sizes (latte_instructions.h): ControlFlowInst 8,
// VertexFetchInst 16.
uint32_t calc_fetch_shader_size(uint32_t attribs) {
    const uint32_t fetches = attribs;
    const uint32_t cf_insts = (fetches + 15u) / 16u + 1u;
    const uint32_t aligned = (8u * cf_insts + 15u) & ~15u;
    return 16u * fetches + aligned;
}

// Latte SQ instruction-word encoders and GX2 attribute-format tables, source-
// verified against Decaf gx2_fetchshader.cpp / gx2_format.cpp and
// latte_instructions.h / latte_enum_sq.h bit layouts.
constexpr uint32_t set_field(uint32_t word, uint32_t value, uint32_t shift,
                             uint32_t width) {
    const uint32_t mask = width >= 32u ? 0xFFFFFFFFu : ((1u << width) - 1u);
    return word | ((value & mask) << shift);
}

// GX2AttribFormat: low five bits select the component layout (gx2_enum.h
// GX2AttribFormatType); the high bits carry INTEGER/SIGNED/SCALED flags.
constexpr uint32_t kAttribInteger = 0x100;
constexpr uint32_t kAttribSigned = 0x200;
constexpr uint32_t kAttribScaled = 0x800;

uint32_t attrib_format_bits(uint32_t format, uint32_t pc) {
    switch (format & 0x1Fu) {
    case 0x00: case 0x01:
        return 8;
    case 0x02: case 0x03: case 0x04:
        return 16;
    case 0x05: case 0x06: case 0x07: case 0x08: case 0x09:
    case 0x0A: case 0x0B:
        return 32;
    case 0x0C: case 0x0D: case 0x0E: case 0x0F:
        return 64;
    case 0x10: case 0x11:
        return 96;
    case 0x12: case 0x13:
        return 128;
    default:
        throw GuestFault("invalid GX2 attribute format", format, 4, pc,
                         MemoryAccess::read);
    }
}

// SQ_DATA_FORMAT (latte_enum_sq.h) for each GX2AttribFormatType.
uint32_t attrib_data_format(uint32_t format, uint32_t pc) {
    switch (format & 0x1Fu) {
    case 0x00: return 1;   // FMT_8
    case 0x01: return 2;   // FMT_4_4
    case 0x02: return 5;   // FMT_16
    case 0x03: return 6;   // FMT_16_FLOAT
    case 0x04: return 7;   // FMT_8_8
    case 0x05: return 13;  // FMT_32
    case 0x06: return 14;  // FMT_32_FLOAT
    case 0x07: return 15;  // FMT_16_16
    case 0x08: return 16;  // FMT_16_16_FLOAT
    case 0x09: return 22;  // FMT_10_11_11_FLOAT
    case 0x0A: return 26;  // FMT_8_8_8_8
    // GX2 TYPE_10_10_10_2 is R10 G10 B10 A2 with R in the low bits: Latte
    // FMT_2_10_10_10 (0x19), as in Cemu's GX2 fetch-format table and in the
    // fetch microcode the games build themselves (Wind Waker HD: 0x19 in
    // every 10_10_10_2 attribute). 0x1B (FMT_10_10_10_2) is the reversed
    // packing, and the renderer has no vertex path for it.
    case 0x0B: return 25;  // FMT_2_10_10_10
    case 0x0C: return 29;  // FMT_32_32
    case 0x0D: return 30;  // FMT_32_32_FLOAT
    case 0x0E: return 31;  // FMT_16_16_16_16
    case 0x0F: return 32;  // FMT_16_16_16_16_FLOAT
    case 0x10: return 47;  // FMT_32_32_32
    case 0x11: return 48;  // FMT_32_32_32_FLOAT
    case 0x12: return 34;  // FMT_32_32_32_32
    case 0x13: return 35;  // FMT_32_32_32_32_FLOAT
    default:
        throw GuestFault("invalid GX2 attribute format", format, 4, pc,
                         MemoryAccess::read);
    }
}

// Format-implied SQ_ENDIAN (getAttribFormatSwapMode -> getSwapModeEndian,
// which is an identity map for None/8In16/8In32). Used when the attribute
// requests GX2EndianSwapMode::Default (3).
uint32_t attrib_format_endian(uint32_t format, uint32_t pc) {
    switch (format & 0x1Fu) {
    case 0x00: case 0x01: case 0x04: case 0x0A:
        return 0;  // SQ_ENDIAN::NONE
    case 0x02: case 0x03: case 0x07: case 0x08: case 0x0E: case 0x0F:
        return 1;  // SQ_ENDIAN::SWAP_8IN16
    case 0x05: case 0x06: case 0x09: case 0x0B: case 0x0C: case 0x0D:
    case 0x10: case 0x11: case 0x12: case 0x13:
        return 2;  // SQ_ENDIAN::SWAP_8IN32
    default:
        throw GuestFault("invalid GX2 attribute format", format, 4, pc,
                         MemoryAccess::read);
    }
}

// Source: Decaf gx2_fetchshader.cpp GX2InitFetchShaderEx, NoTessellation /
// Discrete path (the only fetch-shader configuration the WWHD title-screen
// trace reaches). Emits one VTX clause of vertex-fetch instructions plus a
// VTX_TC + RETURN control-flow clause, byte-identical to the deterministic
// program Decaf generates, and fills the GX2FetchShader struct per WUT.
void init_fetch_shader(GuestMemory& memory, CPUContext& cpu) {
    const uint32_t fetch_shader = cpu.gpr[3];
    const uint32_t buffer = cpu.gpr[4];
    const uint32_t attrib_count = cpu.gpr[5];
    const uint32_t attribs = cpu.gpr[6];
    const uint32_t type = cpu.gpr[7];
    const uint32_t tess_mode = cpu.gpr[8];
    const uint32_t pc = cpu.pc;

    // GX2FetchShaderType::NoTessellation and GX2TessellationMode::Discrete are
    // both value 0; any other configuration is unimplemented and faults loudly
    // rather than emitting an unverified program (matches Decaf's decaf_abort).
    if (type != 0) {
        throw GuestFault("unsupported GX2 tessellated fetch-shader type", type,
                         4, pc, MemoryAccess::read);
    }
    if (tess_mode != 0) {
        throw GuestFault("unsupported GX2 fetch-shader tessellation mode",
                         tess_mode, 4, pc, MemoryAccess::read);
    }

    const uint32_t size = calc_fetch_shader_size(attrib_count);
    const uint32_t fetch_count = attrib_count;
    const uint32_t cf_count = (fetch_count + 15u) / 16u + 1u;
    const uint32_t cf_size = cf_count * 8u;
    const uint32_t fetch_offset = (cf_size + 15u) & ~15u;

    // Preflight every guest range before any write so a fault is atomic.
    memory.validate_range(fetch_shader, 0x20, pc, MemoryAccess::write);
    memory.validate_range(buffer, size, pc, MemoryAccess::write);
    if (attrib_count != 0) {
        memory.validate_range(attribs, attrib_count * 0x20u, pc,
                              MemoryAccess::read);
    }

    // Build the program into a staging buffer, committed only after all
    // attribute reads succeed (an invalid format faults mid-build, atomically).
    std::vector<uint32_t> words(size / 4u, 0u);
    uint32_t num_divisors = 0;
    std::array<uint32_t, 2> divisors{0, 0};

    uint32_t fetch_word = fetch_offset / 4u;
    for (uint32_t i = 0; i < attrib_count; ++i) {
        const uint32_t entry = attribs + i * 0x20u;
        const uint32_t location = read_be32(memory, entry + 0x00, pc);
        const uint32_t attr_buffer = read_be32(memory, entry + 0x04, pc);
        const uint32_t offset = read_be32(memory, entry + 0x08, pc);
        const uint32_t format = read_be32(memory, entry + 0x0C, pc);
        const uint32_t attr_type = read_be32(memory, entry + 0x10, pc);
        const uint32_t alu_divisor = read_be32(memory, entry + 0x14, pc);
        const uint32_t mask = read_be32(memory, entry + 0x18, pc);
        const uint32_t endian_swap = read_be32(memory, entry + 0x1C, pc);

        // Buffer 16 is a tessellation control channel with no emitted fetch;
        // the NoTessellation path never uses it, but skip it faithfully.
        if (attr_buffer == 16) {
            continue;
        }

        // SQ_VTX_WORD0: SEMANTIC fetch from a VS attribute resource
        // (BUFFER_ID = VS_ATTRIB_RESOURCE_0 + buffer - VS_TEX_RESOURCE_0).
        uint32_t word0 = 0;
        word0 = set_field(word0, 1u, 0, 5);                 // VTX_INST SEMANTIC
        word0 = set_field(word0, 0x140u + attr_buffer - 0xA0u, 8, 8);  // BUFFER_ID
        if (attr_type != 0) {
            // Per-instance fetch: select the divisor lane (SQ_SEL W/Y/Z) and
            // accumulate up to two custom divisors into the shader.
            uint32_t sel_x = 0;  // SQ_SEL::SEL_X
            if (alu_divisor == 1) {
                sel_x = 3;  // SEL_W
            } else if (num_divisors >= 1 && alu_divisor == divisors[0]) {
                sel_x = 1;  // SEL_Y
            } else if (num_divisors >= 2 && alu_divisor == divisors[1]) {
                sel_x = 2;  // SEL_Z
            } else if (num_divisors < divisors.size()) {
                divisors[num_divisors] = alu_divisor;
                if (num_divisors == 0) {
                    sel_x = 1;  // SEL_Y
                } else if (num_divisors == 1) {
                    sel_x = 2;  // SEL_Z
                }
                ++num_divisors;
            }
            word0 = set_field(word0, 1u, 5, 2);      // FETCH_TYPE INSTANCE_DATA
            word0 = set_field(word0, sel_x, 24, 2);  // SRC_SEL_X
        } else {
            // Per-vertex fetch: IndexMapNoTess[0] = { GPR 0, channel X }.
            word0 = set_field(word0, 0u, 16, 7);  // SRC_GPR
            word0 = set_field(word0, 0u, 24, 2);  // SRC_SEL_X = SEL_X
        }
        word0 = set_field(word0, attrib_format_bits(format, pc) / 8u - 1u, 26, 6);

        // SQ_VTX_WORD1 (shares the word with SQ_VTX_WORD1_GPR::DST_GPR).
        uint32_t word1 = 0;
        word1 = set_field(word1, location, 0, 7);          // DST_GPR
        word1 = set_field(word1, (mask >> 24) & 0x7u, 9, 3);   // DST_SEL_X
        word1 = set_field(word1, (mask >> 16) & 0x7u, 12, 3);  // DST_SEL_Y
        word1 = set_field(word1, (mask >> 8) & 0x7u, 15, 3);   // DST_SEL_Z
        word1 = set_field(word1, mask & 0x7u, 18, 3);          // DST_SEL_W
        word1 = set_field(word1, attrib_data_format(format, pc), 22, 6);
        uint32_t num_format = 0;  // SQ_NUM_FORMAT::NORM
        if (format & kAttribScaled) {
            num_format = 2;  // SCALED
        } else if (format & kAttribInteger) {
            num_format = 1;  // INT
        }
        const uint32_t format_comp = (format & kAttribSigned) ? 1u : 0u;
        word1 = set_field(word1, num_format, 28, 2);
        word1 = set_field(word1, format_comp, 30, 1);

        // SQ_VTX_WORD2: byte offset, endian swap, mega-fetch flag.
        uint32_t word2 = 0;
        word2 = set_field(word2, offset, 0, 16);
        const uint32_t endian = endian_swap == 3u
                                    ? attrib_format_endian(format, pc)
                                    : (endian_swap & 0x3u);
        word2 = set_field(word2, endian, 16, 2);  // ENDIAN_SWAP
        word2 = set_field(word2, 1u, 19, 1);       // MEGA_FETCH

        words[fetch_word + 0] = word0;
        words[fetch_word + 1] = word1;
        words[fetch_word + 2] = word2;
        words[fetch_word + 3] = 0;  // padding
        fetch_word += 4;
    }

    // VTX_TC control-flow clause: one per 16 vertex fetches (barrier is 0 on
    // the NoTessellation path).
    uint32_t cf_word = 0;
    for (uint32_t i = 0; i + 1 < cf_count && fetch_count != 0; ++i) {
        uint32_t fetches = 16u;
        if (fetch_count < (i + 1u) * 16u) {
            fetches = fetch_count % 16u;
        }
        uint32_t word0 = (fetch_offset + 16u * i * 16u) / 8u;  // ADDR (>> 3)
        uint32_t word1 = 0;
        word1 = set_field(word1, (fetches - 1u) & 0x7u, 10, 3);       // COUNT
        word1 = set_field(word1, ((fetches - 1u) >> 3) & 0x1u, 19, 1);  // COUNT_3
        word1 = set_field(word1, 3u, 23, 7);  // CF_INST VTX_TC
        words[cf_word + 0] = word0;
        words[cf_word + 1] = word1;
        cf_word += 2;
    }

    // Terminating RETURN control-flow instruction with a barrier.
    {
        uint32_t word1 = 0;
        word1 = set_field(word1, 0x14u, 23, 7);  // CF_INST RETURN
        word1 = set_field(word1, 1u, 31, 1);      // BARRIER
        words[cf_word + 0] = 0;
        words[cf_word + 1] = word1;
    }

    // Commit the program as little-endian Latte machine words.
    for (uint32_t i = 0; i < words.size(); ++i) {
        write_le32(memory, buffer + i * 4u, words[i], pc);
    }

    // Fill the GX2FetchShader struct (big-endian be2_val ABI). NoTessellation
    // uses 0 GPRs, so SQ_PGM_RESOURCES_FS::NUM_GPRS (bits 0-7) clears while any
    // other bits the caller left in the register are preserved.
    const uint32_t regs = read_be32(memory, fetch_shader + 0x04, pc);
    write_be32(memory, fetch_shader + 0x00, type, pc);          // type
    write_be32(memory, fetch_shader + 0x04, regs & ~0xFFu, pc);  // sq_pgm_resources_fs
    write_be32(memory, fetch_shader + 0x08, size, pc);          // size
    write_be32(memory, fetch_shader + 0x0C, buffer, pc);        // data
    write_be32(memory, fetch_shader + 0x10, attrib_count, pc);  // attribCount
    write_be32(memory, fetch_shader + 0x14, num_divisors, pc);  // numDivisors
    write_be32(memory, fetch_shader + 0x18, divisors[0], pc);   // divisors[0]
    write_be32(memory, fetch_shader + 0x1C, divisors[1], pc);   // divisors[1]
}

// Source: Decaf gx2_sampler.cpp GX2InitSampler + latte_registers_sq.h
// SQ_TEX_SAMPLER_WORD{0,1,2}_N bitfields. Packs the three deterministic
// Latte sampler-register words Decaf computes into the GX2Sampler struct
// (three be2_val<> words at offsets 0x00/0x04/0x08, struct size 0x0C).
void init_sampler(GuestMemory& memory, CPUContext& cpu) {
    const uint32_t sampler = cpu.gpr[3];
    const uint32_t clamp_mode = cpu.gpr[4];    // GX2TexClampMode
    const uint32_t min_mag_filter = cpu.gpr[5];  // GX2TexXYFilterMode
    const uint32_t pc = cpu.pc;

    // WORD0: CLAMP_X/Y/Z (bits 0/3/6, 3 bits each) = clampMode;
    // XY_MAG_FILTER (bits 9-11), XY_MIN_FILTER (bits 12-14) = minMagFilter.
    // The GX2 enum values are stored verbatim (static_cast to the SQ enum).
    uint32_t word0 = 0;
    word0 = set_field(word0, clamp_mode, 0, 3);        // CLAMP_X
    word0 = set_field(word0, clamp_mode, 3, 3);        // CLAMP_Y
    word0 = set_field(word0, clamp_mode, 6, 3);        // CLAMP_Z
    word0 = set_field(word0, min_mag_filter, 9, 3);    // XY_MAG_FILTER
    word0 = set_field(word0, min_mag_filter, 12, 3);   // XY_MIN_FILTER
    // zgfx3 NWIIU_SAMPLER_INIT_DEFAULTS: Cemu's defaults (Z / MIP filter POINT,
    // TEX_ARRAY_OVERRIDE); off = the decaf words above.
    word0 |= sampler_init_default_bits(sampler_init_defaults_enabled());

    // WORD1: MAX_LOD (bits 10-19) = fixed_from_data<ufixed_4_6_t>(1023),
    // i.e. the raw 10-bit fixed-point representation 1023. MIN_LOD/LOD_BIAS 0.
    uint32_t word1 = 0;
    word1 = set_field(word1, 1023u, 10, 10);           // MAX_LOD

    // WORD2: TYPE (bit 31) = true.
    uint32_t word2 = 0;
    word2 = set_field(word2, 1u, 31, 1);               // TYPE

    // Preflight the full struct-out range so a fault is atomic (no write).
    memory.validate_range(sampler, 0x0C, pc, MemoryAccess::write);

    // be2_val<> words: big-endian, matching the GX2Sampler struct ABI.
    write_be32(memory, sampler + 0x00, word0, pc);
    write_be32(memory, sampler + 0x04, word1, pc);
    write_be32(memory, sampler + 0x08, word2, pc);
}

// Source: Decaf gx2_contextstate.cpp GX2GetContextStateDisplayList +
// gx2_contextstate.h GX2ContextState layout. Returns the address of the
// context state's shadow display list (struct offset 0x9E00) and its recorded
// size (offset 0x9804) through the two optional out-pointers. NULL out-
// pointers are skipped, matching Decaf's `if (outX)` guards.
void get_context_state_display_list(GuestMemory& memory, CPUContext& cpu) {
    const uint32_t state = cpu.gpr[3];
    const uint32_t out_display_list = cpu.gpr[4];
    const uint32_t out_size = cpu.gpr[5];
    const uint32_t pc = cpu.pc;

    // Preflight every guest access before writing so a fault is atomic.
    if (out_display_list != 0) {
        memory.validate_range(out_display_list, 4, pc, MemoryAccess::write);
    }
    uint32_t size = 0;
    if (out_size != 0) {
        memory.validate_range(state + kContextDisplayListSizeOffset, 4, pc,
                              MemoryAccess::read);
        memory.validate_range(out_size, 4, pc, MemoryAccess::write);
        size = read_be32(memory, state + kContextDisplayListSizeOffset, pc);
    }

    if (out_display_list != 0) {
        write_be32(memory, out_display_list,
                   state + kContextDisplayListOffset, pc);
    }
    if (out_size != 0) {
        write_be32(memory, out_size, size, pc);
    }
}

// Decaf's R600 AddrLib ComputeHtileInfo for 8x8 blocks on Latte:
// 32 bits per block, 256x256 metadata tiles, 4 KiB size alignment.
void calc_depth_buffer_hiz_info(GuestMemory& memory, CPUContext& cpu) {
    const uint32_t depth_buffer = cpu.gpr[3];
    const uint32_t out_size = cpu.gpr[4];
    const uint32_t out_alignment = cpu.gpr[5];
    const uint32_t pc = cpu.pc;
    const uint64_t pitch =
        (uint64_t{read_be32(memory, depth_buffer + 0x3C, pc)} + 0xFF) &
        ~uint64_t{0xFF};
    const uint64_t height =
        (uint64_t{read_be32(memory, depth_buffer + 0x08, pc)} + 0xFF) &
        ~uint64_t{0xFF};
    const uint64_t slices =
        read_be32(memory, depth_buffer + 0x0C, pc);
    if ((pitch != 0 &&
         height > std::numeric_limits<uint64_t>::max() / pitch) ||
        (pitch * height != 0 &&
         slices > std::numeric_limits<uint64_t>::max() / (pitch * height))) {
        throw GuestFault("GX2 HiZ size overflow", depth_buffer, 0xAC, pc,
                         MemoryAccess::read);
    }
    const uint64_t bytes = pitch * height * slices / 16;
    const uint64_t aligned = (bytes + 0xFFF) & ~uint64_t{0xFFF};
    if (aligned > std::numeric_limits<uint32_t>::max()) {
        throw GuestFault("GX2 HiZ size overflow", depth_buffer, 0xAC, pc,
                         MemoryAccess::read);
    }

    memory.validate_range(depth_buffer + 0x84, 4, pc, MemoryAccess::write);
    if (out_size != 0) {
        memory.validate_range(out_size, 4, pc, MemoryAccess::write);
    }
    if (out_alignment != 0) {
        memory.validate_range(out_alignment, 4, pc, MemoryAccess::write);
    }
    write_be32(memory, depth_buffer + 0x84,
               static_cast<uint32_t>(aligned), pc);
    if (out_size != 0) {
        write_be32(memory, out_size, static_cast<uint32_t>(aligned), pc);
    }
    if (out_alignment != 0) {
        write_be32(memory, out_alignment, 0x200, pc);
    }
}

// Source: Decaf gx2_surface.cpp GX2CalcSurfaceSizeAndAlignment. Reads the guest
// GX2Surface (WUT gx2/surface.h layout, size 0x74), computes the AddrLib size /
// alignment / pitch / resolved tile mode via latte_surface, and writes the
// computed fields back big-endian after validating the full struct range so a
// fault is atomic. Unreached tile-mode/format/feature combos throw a structured
// unsupported stop rather than guessing.
void calc_surface_size_and_alignment(GuestMemory& memory, CPUContext& cpu) {
    const uint32_t address = cpu.gpr[3];
    const uint32_t pc = cpu.pc;

    LatteSurfaceDescriptor descriptor{
        read_be32(memory, address + 0x00, pc),  // dim
        read_be32(memory, address + 0x04, pc),  // width
        read_be32(memory, address + 0x08, pc),  // height
        read_be32(memory, address + 0x0C, pc),  // depth
        read_be32(memory, address + 0x10, pc),  // mipLevels
        read_be32(memory, address + 0x14, pc),  // format
        read_be32(memory, address + 0x18, pc),  // aa
        read_be32(memory, address + 0x1C, pc),  // use
        read_be32(memory, address + 0x30, pc),  // tileMode
        read_be32(memory, address + 0x34, pc),  // swizzle
    };

    const auto result = calculate_surface_size_and_alignment(descriptor);
    if (const auto* error = std::get_if<LatteSurfaceComputeError>(&result)) {
        throw GuestFault(
            std::string{"unsupported GX2 surface layout: "} +
                "dim=" + std::to_string(error->dim) +
                " format=" + std::to_string(error->format) +
                " aa=" + std::to_string(error->aa) +
                " tileMode=" + std::to_string(error->tile_mode) +
                " mipLevels=" + std::to_string(error->mip_levels) +
                " width=" + std::to_string(descriptor.width) +
                " height=" + std::to_string(descriptor.height) +
                " depth=" + std::to_string(descriptor.depth) +
                " use=" + std::to_string(descriptor.use) +
                " error=" + std::to_string(static_cast<unsigned>(error->code)),
            address, 0x74, pc, MemoryAccess::read);
    }
    const auto& layout = std::get<LatteSurfaceLayout>(result);

    // Preflight the full struct range so no field is written on a fault.
    memory.validate_range(address, 0x74, pc, MemoryAccess::write);

    write_be32(memory, address + 0x10, layout.mip_levels, pc);   // mipLevels
    write_be32(memory, address + 0x20, layout.image_size, pc);   // imageSize
    write_be32(memory, address + 0x28, layout.mipmap_size, pc);  // mipmapSize
    write_be32(memory, address + 0x30, layout.tile_mode, pc);    // tileMode
    write_be32(memory, address + 0x34, layout.swizzle, pc);      // swizzle
    write_be32(memory, address + 0x38, layout.alignment, pc);    // alignment
    write_be32(memory, address + 0x3C, layout.pitch, pc);        // pitch
    for (size_t index = 0; index < layout.mip_level_offsets.size(); ++index) {
        write_be32(memory, address + 0x40 + static_cast<uint32_t>(index * 4),
                   layout.mip_level_offsets[index], pc);
    }
}
// The color copy scales; the depth copy preserves top-left coordinates.
// Each instantiation keeps two bounded geometry plans per caller thread.
template <bool Scaled>
bool copy_surface_from_table(const std::array<uint32_t, 13>& key,
                             std::span<const uint8_t> src_bytes,
                             std::span<uint8_t> dst_bytes,
                             uint32_t source_image, uint32_t pc,
                             const char* fault_reason) {
    const auto& [source_width, source_height, source_pitch, source_mode,
                 source_swizzle, source_image_size, destination_width,
                 destination_height, destination_pitch, destination_mode,
                 destination_swizzle, destination_image_size,
                 bytes_per_element] = key;
    if (NWII_CACHED_GETENV("NWIIU_SURFACE_COPY_TABLE") == nullptr ||
        uint64_t{destination_width} * destination_height > 2u * 1024u * 1024u)
        return false;
    // Cache geometry only: source/destination pixels remain freshly staged
    // on every call, including when the guest rewrites the same image.
    using Key = std::array<uint32_t, 13>;
    struct Plan {
        Key key{};
        std::vector<std::pair<uint32_t, uint32_t>> offsets;
        struct Run { uint32_t source, destination, bytes; };
        std::vector<Run> runs;
    };
    // Two bounded plans per caller thread; no cross-runtime shared state.
    static thread_local std::array<Plan, 2> plans;
    static thread_local unsigned next_plan = 0;
    Plan* plan = nullptr;
    for (auto& entry : plans) {
        if (entry.key == key && (!entry.offsets.empty() || !entry.runs.empty())) plan = &entry;
    }
    if (plan == nullptr) {
        Plan built;
        built.key = key;
        built.offsets.reserve(size_t{destination_width} * destination_height);
        for (uint32_t y = 0; y < destination_height; ++y) {
            const uint32_t sy = Scaled ? uint64_t{source_height} * y / destination_height : y;
            for (uint32_t x = 0; x < destination_width; ++x) {
                const uint32_t sx = Scaled ? uint64_t{source_width} * x / destination_width : x;
                const uint32_t src = surface_pixel_offset(
                    sx, sy, source_pitch, source_mode, source_swizzle,
                    bytes_per_element);
                const uint32_t dst = surface_pixel_offset(
                    x, y, destination_pitch, destination_mode,
                    destination_swizzle, bytes_per_element);
                if (uint64_t{src} + bytes_per_element > source_image_size ||
                    uint64_t{dst} + bytes_per_element > destination_image_size) {
                    throw GuestFault(fault_reason,
                                     source_image + src, bytes_per_element,
                                     pc, MemoryAccess::read);
                }
                built.offsets.emplace_back(src, dst);
            }
        }
        if (!Scaled || (source_width == destination_width &&
                        source_height == destination_height)) {
            // Equal-size color copies also preserve coordinates, so they can
            // use the same contiguous runs as depth copies.
            // Source bytes are immutable during this staged copy. Ordering by
            // destination joins physically adjacent tiled pixels while leaving
            // destination padding untouched.
            std::sort(built.offsets.begin(), built.offsets.end(),
                      [](const auto& a, const auto& b) { return a.second < b.second; });
            for (const auto& [src, dst] : built.offsets) {
                if (!built.runs.empty() &&
                    built.runs.back().source + built.runs.back().bytes == src &&
                    built.runs.back().destination + built.runs.back().bytes == dst) {
                    built.runs.back().bytes += bytes_per_element;
                } else {
                    built.runs.push_back({src, dst, bytes_per_element});
                }
            }
            built.offsets.clear();
            built.offsets.shrink_to_fit();
        }
        plan = &plans[next_plan];
        *plan = std::move(built);
        next_plan ^= 1;
    }
    if (!plan->runs.empty()) {
        for (const auto& run : plan->runs)
            std::memcpy(dst_bytes.data() + run.destination,
                        src_bytes.data() + run.source, run.bytes);
    } else if (bytes_per_element == 4) {
        for (const auto& [src, dst] : plan->offsets) {
            std::memcpy(dst_bytes.data() + dst, src_bytes.data() + src, 4);
        }
    } else {
        for (const auto& [src, dst] : plan->offsets) {
            std::memcpy(dst_bytes.data() + dst, src_bytes.data() + src, 2);
        }
    }
    return true;
}

// tphd-gx2: tiled guest bytes of one level of a GX2Surface (slice 0, no AA),
// for GX2AllocateTilingApertureEx and the generic GX2CopySurface path.
// nullopt = a layout the runtime does not
// tile (tile modes other than linear aligned / 1D / 2D thin1, slices, AA).
struct ApertureGeometry {
    uint32_t image{}, image_size{}, pitch{}, width{}, height{}, mode{}, swizzle{},
        bytes_per_element{};
};
template <class Memory>
std::optional<ApertureGeometry> aperture_geometry(Memory& memory, uint32_t surface,
                                                  uint32_t level, uint32_t slice, uint32_t pc) {
    memory.validate_range(surface, kCopySurfaceDescriptorSize, pc, MemoryAccess::read);
    const uint32_t width = read_be32(memory, surface + 0x04, pc);
    const uint32_t height = read_be32(memory, surface + 0x08, pc);
    const uint32_t levels = std::max<uint32_t>(read_be32(memory, surface + 0x10, pc), 1);
    const uint32_t format = read_be32(memory, surface + 0x14, pc);
    const uint32_t aa = read_be32(memory, surface + 0x18, pc);
    const uint32_t image_size = read_be32(memory, surface + 0x20, pc);
    const uint32_t image = read_be32(memory, surface + 0x24, pc);
    const uint32_t mip_ptr = read_be32(memory, surface + 0x2C, pc);
    const uint32_t tile_mode = read_be32(memory, surface + 0x30, pc);
    const uint32_t swizzle = read_be32(memory, surface + 0x34, pc);
    const auto bits = gx2_surface_format_bits(format);
    if (aa != 0 || slice != 0 || level >= levels || level > 13 || !bits || *bits < 8 ||
        (*bits % 8) != 0 || width == 0 || height == 0) {
        return std::nullopt;
    }
    const auto layout = latte_mip_level_layout(tile_mode, format, width, height, level);
    if (!layout) return std::nullopt;
    ApertureGeometry g;
    g.image = level == 0 ? image
              : level == 1 ? mip_ptr
                           : mip_ptr + read_be32(memory, surface + 0x40 + (level - 1) * 4, pc);
    g.image_size = level == 0 ? std::min(image_size, layout->size) : layout->size;
    // level 0: the descriptor's pitch (what GX2CalcSurfaceSizeAndAlignment wrote,
    // and what the legacy copy and the renderer use); deeper levels: AddrLib.
    const uint32_t descriptor_pitch = read_be32(memory, surface + 0x3C, pc);
    g.pitch = level == 0 && descriptor_pitch >= layout->width ? descriptor_pitch : layout->pitch;
    if (level == 0 && image_size != 0) g.image_size = image_size;
    g.width = layout->width;
    g.height = layout->height;
    g.mode = layout->tile_mode;
    g.swizzle = swizzle;
    g.bytes_per_element = *bits / 8;
    if (g.image == 0 || g.pitch < g.width) return std::nullopt;
    return g;
}

// tphd-gx2: GX2CopySurface for what the legacy path below refuses: any format
// whose element is a whole number of bytes (BC formats copy 4x4 blocks, same
// block size only), any mip level on either side (r4 / r7), slice 0, no AA,
// tile modes linear aligned / 1D / 2D thin1. Nearest-texel scaling like the
// legacy loop; source and destination elements must have the same size.
// false = not handled (the caller still refuses the layout).
template <class Memory>
bool copy_surface_generic(Memory& memory, uint32_t source, uint32_t destination,
                          const std::array<uint32_t, 5>& args, uint32_t pc) {
    if (args[1] != 0 || args[3] != 0) return false;  // slices
    const auto src = aperture_geometry(memory, source, args[0], 0, pc);
    const auto dst = aperture_geometry(memory, destination, args[2], 0, pc);
    if (!src || !dst || src->bytes_per_element != dst->bytes_per_element) return false;
    const auto block = [&](uint32_t descriptor) {
        const uint32_t f = read_be32(memory, descriptor + 0x14, pc) & 0x3Fu;
        return f >= 0x31 && f <= 0x35;
    };
    const bool bc = block(source);
    if (bc != block(destination) ||
        (bc && (src->width != dst->width || src->height != dst->height))) {
        return false;
    }
    memory.validate_range(src->image, src->image_size, pc, MemoryAccess::read);
    memory.validate_range(dst->image, dst->image_size, pc, MemoryAccess::write);
    std::vector<uint8_t> src_bytes(src->image_size), dst_bytes(dst->image_size);
    memory.read_bytes(src->image, src_bytes, pc);
    memory.read_bytes(dst->image, dst_bytes, pc);
    const uint32_t bpe = src->bytes_per_element;
    for (uint32_t y = 0; y < dst->height; ++y) {
        const uint32_t sy = static_cast<uint32_t>(uint64_t{src->height} * y / dst->height);
        for (uint32_t x = 0; x < dst->width; ++x) {
            const uint32_t sx = static_cast<uint32_t>(uint64_t{src->width} * x / dst->width);
            const uint64_t so = surface_pixel_offset(sx, sy, src->pitch, src->mode, src->swizzle, bpe);
            const uint64_t d = surface_pixel_offset(x, y, dst->pitch, dst->mode, dst->swizzle, bpe);
            if (so + bpe > src_bytes.size() || d + bpe > dst_bytes.size()) continue;
            std::memcpy(dst_bytes.data() + d, src_bytes.data() + so, bpe);
        }
    }
    memory.write_bytes(dst->image, dst_bytes, pc);
    if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr) {
        std::fprintf(stderr, "GX2_COPY_GENERIC src=%08X mip %u %ux%u dst=%08X mip %u %ux%u bpe=%u\n",
                     source, args[0], src->width, src->height, destination, args[2], dst->width,
                     dst->height, bpe);
    }
    return true;
}

// args = r4, r5, r7, r8, r9 of the GX2CopySurface call (mip / slice args;
// the legacy path needs all 0, other layouts go to copy_surface_generic; r9 is
// only traced).
// allow_generic=false: `args` is not the exact per-argument form (the csrender
// fallback only has the OR of the mip/slice args), so only the legacy layouts copy.
template <class Memory>
void copy_surface_values(Memory& memory, uint32_t source, uint32_t destination,
                         const std::array<uint32_t, 5>& args, uint32_t pc,
                         bool allow_generic = true) {
    constexpr uint32_t surface_size = 0x74;
    constexpr uint32_t tiled_1d_thin1 = 2;
    constexpr uint32_t tiled_2d_thin1 = 4;
    memory.validate_range(source, surface_size, pc, MemoryAccess::read);
    memory.validate_range(destination, surface_size, pc, MemoryAccess::read);

    const uint32_t source_width = read_be32(memory, source + 0x04, pc);
    const uint32_t source_height = read_be32(memory, source + 0x08, pc);
    const uint32_t destination_width =
        read_be32(memory, destination + 0x04, pc);
    const uint32_t destination_height =
        read_be32(memory, destination + 0x08, pc);
    const uint32_t source_format = read_be32(memory, source + 0x14, pc);
    const uint32_t destination_format =
        read_be32(memory, destination + 0x14, pc);
    const uint32_t source_aa = read_be32(memory, source + 0x18, pc);
    const uint32_t destination_aa =
        read_be32(memory, destination + 0x18, pc);
    const uint32_t source_image_size = read_be32(memory, source + 0x20, pc);
    const uint32_t destination_image_size =
        read_be32(memory, destination + 0x20, pc);
    const uint32_t source_image = read_be32(memory, source + 0x24, pc);
    const uint32_t destination_image =
        read_be32(memory, destination + 0x24, pc);
    const uint32_t source_mode = read_be32(memory, source + 0x30, pc);
    const uint32_t destination_mode =
        read_be32(memory, destination + 0x30, pc);
    const uint32_t source_swizzle = read_be32(memory, source + 0x34, pc);
    const uint32_t destination_swizzle =
        read_be32(memory, destination + 0x34, pc);
    const uint32_t source_pitch = read_be32(memory, source + 0x3C, pc);
    const uint32_t destination_pitch =
        read_be32(memory, destination + 0x3C, pc);

    uint32_t bytes_per_element = 0;
    switch (source_format & 0x3Fu) {
    case 0x07:
        bytes_per_element = 2;
        break;
    case 0x0E:
    case 0x16:
        bytes_per_element = 4;
        break;
    case 0x1A:
        bytes_per_element = 4;
        break;
    }

    if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr) {
        std::fprintf(stderr,
                     "GX2_COPY_TRACE src=%08X dst=%08X args=%u/%u/%u/%u/%u\n"
                     " src=%ux%u fmt=%08X aa=%u image=%08X/%u mode=%u swz=%08X pitch=%u\n"
                     " dst=%ux%u fmt=%08X aa=%u image=%08X/%u mode=%u swz=%08X pitch=%u\n",
                     source, destination, args[0], args[1],
                     args[2], args[3], args[4], source_width,
                     source_height, source_format, source_aa, source_image,
                     source_image_size, source_mode, source_swizzle,
                     source_pitch, destination_width, destination_height,
                     destination_format, destination_aa, destination_image,
                     destination_image_size, destination_mode,
                     destination_swizzle, destination_pitch);
    }

    const auto supported_mode = supported_surface_mode;
    if (args[0] != 0 || args[1] != 0 || args[2] != 0 ||
        args[3] != 0 || bytes_per_element == 0 ||
        destination_format != source_format || source_aa != 0 ||
        destination_aa != 0 || source_width == 0 || source_height == 0 ||
        destination_width == 0 || destination_height == 0 ||
        !supported_mode(source_mode) || !supported_mode(destination_mode)) {
        if (allow_generic && copy_surface_generic(memory, source, destination, args, pc)) return;
        throw GuestFault("unsupported GX2CopySurface layout", source,
                         surface_size, pc, MemoryAccess::read);
    }

    const auto required_size = [bytes_per_element](
                                   uint32_t pitch, uint32_t height,
                                   uint32_t mode) -> uint64_t {
        if (pitch == 0 ||
            (mode == tiled_1d_thin1 && (pitch & 7u) != 0) ||
            (mode == tiled_2d_thin1 && (pitch & 31u) != 0)) {
            return std::numeric_limits<uint64_t>::max();
        }
        const uint64_t stored_height =
            mode == tiled_1d_thin1
                ? (static_cast<uint64_t>(height) + 7u) & ~uint64_t{7}
            : mode == tiled_2d_thin1
                ? (static_cast<uint64_t>(height) + 15u) & ~uint64_t{15}
                : height;
        return static_cast<uint64_t>(pitch) * stored_height *
               bytes_per_element;
    };
    if (source_pitch < source_width ||
        destination_pitch < destination_width ||
        required_size(source_pitch, source_height, source_mode) >
            source_image_size ||
        required_size(destination_pitch, destination_height,
                      destination_mode) > destination_image_size) {
        throw GuestFault("invalid GX2CopySurface image size", source,
                         surface_size, pc, MemoryAccess::read);
    }
    memory.validate_range(source_image, source_image_size, pc,
                          MemoryAccess::read);
    memory.validate_range(destination_image, destination_image_size, pc,
                          MemoryAccess::write);

    // stage both images in host buffers; the per-byte guest
    // read8/write8 (each with a permission check) dominated the title frame.
    std::vector<uint8_t> src_bytes(source_image_size);
    std::vector<uint8_t> dst_bytes(destination_image_size);
    memory.read_bytes(source_image, src_bytes, pc);
    memory.read_bytes(destination_image, dst_bytes, pc);
    if (copy_surface_from_table<true>(
            {source_width, source_height, source_pitch, source_mode,
             source_swizzle, source_image_size, destination_width,
             destination_height, destination_pitch, destination_mode,
             destination_swizzle, destination_image_size, bytes_per_element},
            src_bytes, dst_bytes, source_image, pc,
            "GX2CopySurface pixel exceeds surface")) {
        memory.write_bytes(destination_image, dst_bytes, pc);
        return;
    }
    for (uint32_t y = 0; y < destination_height; ++y) {
        const uint32_t source_y = static_cast<uint32_t>(
            static_cast<uint64_t>(source_height) * y / destination_height);
        for (uint32_t x = 0; x < destination_width; ++x) {
            const uint32_t source_x = static_cast<uint32_t>(
                static_cast<uint64_t>(source_width) * x / destination_width);
            const uint32_t source_offset = surface_pixel_offset(
                source_x, source_y, source_pitch, source_mode, source_swizzle,
                bytes_per_element);
            const uint32_t destination_offset = surface_pixel_offset(
                x, y, destination_pitch, destination_mode,
                destination_swizzle, bytes_per_element);
            if (source_offset + bytes_per_element > source_image_size ||
                destination_offset + bytes_per_element >
                    destination_image_size) {
                throw GuestFault("GX2CopySurface pixel exceeds surface",
                                 source_image + source_offset,
                                 bytes_per_element, pc, MemoryAccess::read);
            }
            std::memcpy(dst_bytes.data() + destination_offset,
                        src_bytes.data() + source_offset, bytes_per_element);
        }
    }
    memory.write_bytes(destination_image, dst_bytes, pc);
}

void copy_surface(GuestMemory& memory, CPUContext& cpu) {
    copy_surface_values(memory, cpu.gpr[3], cpu.gpr[6],
                        {cpu.gpr[4], cpu.gpr[5], cpu.gpr[7], cpu.gpr[8], cpu.gpr[9]},
                        cpu.pc);
}

// Linear (row stride pitch * bpe) <-> tiled; elements outside `tiled` are skipped.
void aperture_copy(const ApertureGeometry& g, std::vector<uint8_t>& tiled,
                   std::vector<uint8_t>& linear, bool to_linear) {
    const uint32_t bpe = g.bytes_per_element;
    for (uint32_t y = 0; y < g.height; ++y) {
        for (uint32_t x = 0; x < g.width; ++x) {
            const uint64_t t = surface_pixel_offset(x, y, g.pitch, g.mode, g.swizzle, bpe);
            const uint64_t l = (uint64_t{y} * g.pitch + x) * bpe;
            if (t + bpe > tiled.size() || l + bpe > linear.size()) continue;
            if (to_linear) std::memcpy(linear.data() + l, tiled.data() + t, bpe);
            else std::memcpy(tiled.data() + t, linear.data() + l, bpe);
        }
    }
}

constexpr uint32_t kTilingApertureBase = 0xE8000000;  // DC-invalid window (OSIsAddressRangeDCValid)
constexpr uint32_t kTilingApertureSize = 0x02000000;  // 32 MB, as Cemu

// Cemu's GX2ConvertDepthBufferToTextureSurface copies the depth surface into a
// texture surface with GX2CopySurface semantics. The title's reached call uses
// one un-antialiased slice, so perform the same layout-aware pixel copy here.
template <class Memory>
void convert_depth_values(Memory& memory, uint32_t depth_buffer,
                          uint32_t destination, uint32_t destination_mip,
                          uint32_t destination_slice, uint32_t pc) {
    constexpr uint32_t kSurfaceSize = 0x74;
    memory.validate_range(depth_buffer, kDepthBufferSize, pc,
                          MemoryAccess::read);
    memory.validate_range(destination, kSurfaceSize, pc, MemoryAccess::read);

    const uint32_t source_mip = read_be32(memory, depth_buffer + 0x74, pc);
    const uint32_t source_slice = read_be32(memory, depth_buffer + 0x78, pc);
    const uint32_t source_slices = std::max<uint32_t>(
        1u, read_be32(memory, depth_buffer + 0x7C, pc));
    const uint32_t source_width = read_be32(memory, depth_buffer + 0x04, pc);
    const uint32_t source_height = read_be32(memory, depth_buffer + 0x08, pc);
    const uint32_t destination_width =
        read_be32(memory, destination + 0x04, pc);
    const uint32_t destination_height =
        read_be32(memory, destination + 0x08, pc);
    const uint32_t source_format = read_be32(memory, depth_buffer + 0x14, pc);
    const uint32_t destination_format =
        read_be32(memory, destination + 0x14, pc);
    const uint32_t source_aa = read_be32(memory, depth_buffer + 0x18, pc);
    const uint32_t destination_aa =
        read_be32(memory, destination + 0x18, pc);
    const uint32_t source_image_size =
        read_be32(memory, depth_buffer + 0x20, pc);
    const uint32_t destination_image_size =
        read_be32(memory, destination + 0x20, pc);
    const uint32_t source_image = read_be32(memory, depth_buffer + 0x24, pc);
    const uint32_t destination_image =
        read_be32(memory, destination + 0x24, pc);
    const uint32_t source_mode = read_be32(memory, depth_buffer + 0x30, pc);
    const uint32_t destination_mode =
        read_be32(memory, destination + 0x30, pc);
    const uint32_t source_swizzle =
        read_be32(memory, depth_buffer + 0x34, pc);
    const uint32_t destination_swizzle =
        read_be32(memory, destination + 0x34, pc);
    const uint32_t source_pitch = read_be32(memory, depth_buffer + 0x3C, pc);
    const uint32_t destination_pitch =
        read_be32(memory, destination + 0x3C, pc);

    const auto source_bits = gx2_surface_format_bits(source_format);
    const auto destination_bits = gx2_surface_format_bits(destination_format);
    if (source_mip != 0 || destination_mip != 0 || source_slice != 0 ||
        destination_slice != 0 || source_slices != 1 || source_aa != 0 ||
        destination_aa != 0 || source_width == 0 || source_height == 0 ||
        destination_width == 0 || destination_height == 0 ||
        destination_width > source_width ||
        destination_height > source_height || !source_bits ||
        !destination_bits || *source_bits != *destination_bits ||
        (*source_bits != 16 && *source_bits != 32) ||
        !supported_surface_mode(source_mode) ||
        !supported_surface_mode(destination_mode) || source_pitch == 0 ||
        destination_pitch == 0 || source_image_size < *source_bits / 8 ||
        destination_image_size < *source_bits / 8 || source_image == 0 ||
        destination_image == 0) {
        throw GuestFault("unsupported GX2 depth-to-texture layout",
                         depth_buffer, kDepthBufferSize, pc,
                         MemoryAccess::read);
    }
    if (source_image == destination_image) {
        return;
    }

    memory.validate_range(source_image, source_image_size, pc,
                          MemoryAccess::read);
    memory.validate_range(destination_image, destination_image_size, pc,
                          MemoryAccess::write);
    std::vector<uint8_t> staged_source;
    std::span<const uint8_t> source_bytes;
    if (NWII_CACHED_GETENV("NWIIU_DEPTH_COPY_VIEW") != nullptr) {
        // Borrow only a complete contiguous source. Destination writes happen
        // after all pixel reads, so overlapping guest images remain safe.
        memory.visit_bytes(source_image, source_image_size, pc,
            [&](const uint8_t* data, size_t count) {
                if (count == source_image_size) source_bytes = {data, count};
            });
    }
    if (source_bytes.empty()) {
        staged_source.resize(source_image_size);
        memory.read_bytes(source_image, staged_source, pc);
        source_bytes = staged_source;
    }
    const uint32_t bytes_per_element = *source_bits / 8;
    std::vector<uint8_t> dst_bytes(destination_image_size);
    memory.read_bytes(destination_image, dst_bytes, pc);
    if (copy_surface_from_table<false>(
            {source_width, source_height, source_pitch, source_mode,
             source_swizzle, source_image_size, destination_width,
             destination_height, destination_pitch, destination_mode,
             destination_swizzle, destination_image_size, bytes_per_element},
            source_bytes, dst_bytes, source_image, pc,
            "GX2 depth-to-texture pixel exceeds surface")) {
        memory.write_bytes(destination_image, dst_bytes, pc);
        return;
    }
    for (uint32_t y = 0; y < destination_height; ++y) {
        for (uint32_t x = 0; x < destination_width; ++x) {
            const uint32_t source_offset = surface_pixel_offset(
                x, y, source_pitch, source_mode, source_swizzle,
                bytes_per_element);
            const uint32_t destination_offset = surface_pixel_offset(
                x, y, destination_pitch, destination_mode,
                destination_swizzle, bytes_per_element);
            if (source_offset > source_image_size - bytes_per_element ||
                destination_offset >
                    destination_image_size - bytes_per_element) {
                throw GuestFault("GX2 depth-to-texture pixel exceeds surface",
                                 source_image + source_offset,
                                 bytes_per_element, pc, MemoryAccess::read);
            }
            std::memcpy(dst_bytes.data() + destination_offset,
                        source_bytes.data() + source_offset, bytes_per_element);
        }
    }
    memory.write_bytes(destination_image, dst_bytes, pc);
}

void convert_depth_buffer_to_texture_surface(GuestMemory& memory,
                                             CPUContext& cpu) {
    convert_depth_values(memory, cpu.gpr[3], cpu.gpr[4], cpu.gpr[5], cpu.gpr[6],
                         cpu.pc);
}

// Source: Decaf gx2_texture.cpp GX2InitTextureRegs + latte_registers_sq.h
// SQ_TEX_RESOURCE_WORD{0,1,4,5,6}_N bit layouts / latte_enum_sq.h enum values.
// Packs the five deterministic Latte texture-resource register words from the
// guest GX2Texture (WUT gx2/texture.h, size 0x9C) and writes them back (plus
// the clamped minimum view/surface fields) big-endian after validating the
// full struct range so a fault is atomic. Pure register packing, no PM4/draw.
void init_texture_regs(GuestMemory& memory, CPUContext& cpu) {
    const uint32_t address = cpu.gpr[3];
    const uint32_t pc = cpu.pc;
    if (address == 0 &&
        NWII_CACHED_GETENV("NWIIU_COLOR_TABLE_TRACE") != nullptr) {
        std::fprintf(stderr,
                     "COLOR_NULL_GX2_TEXTURE_REGS pc=%08X lr=%08X "
                     "r3=%08X r4=%08X r5=%08X r6=%08X\n",
                     pc, cpu.lr, address, cpu.gpr[4], cpu.gpr[5],
                     cpu.gpr[6]);
    }

    // This title's caller adds 4 to a null optional texture pointer. Treat
    // that derived value as a null texture instead of scribbling GX2 register
    // words into guest address 0x94, which later becomes a table offset.
    if (address == 4u) {
        if (NWII_CACHED_GETENV("NWIIU_COLOR_TABLE_TRACE") != nullptr) {
            std::fprintf(stderr,
                         "COLOR_SKIP_LOW_GX2_TEXTURE_REGS pc=%08X lr=%08X "
                         "address=%08X\n",
                         pc, cpu.lr, address);
        }
        return;
    }

    // Preflight the full struct range up front so a short/unbacked struct
    // faults before any field is read or written (atomic).
    memory.validate_range(address, 0x9C, pc, MemoryAccess::write);

    // Surface fields (WUT GX2Surface layout).
    const uint32_t dim = read_be32(memory, address + 0x00, pc);
    const uint32_t width = std::max<uint32_t>(
        1u, read_be32(memory, address + 0x04, pc));
    const uint32_t height = std::max<uint32_t>(
        1u, read_be32(memory, address + 0x08, pc));
    const uint32_t depth = std::max<uint32_t>(
        1u, read_be32(memory, address + 0x0C, pc));
    const uint32_t mip_levels = std::max<uint32_t>(
        1u, read_be32(memory, address + 0x10, pc));
    const uint32_t format = read_be32(memory, address + 0x14, pc);
    const uint32_t aa = read_be32(memory, address + 0x18, pc);
    const uint32_t use = read_be32(memory, address + 0x1C, pc);
    const uint32_t tile_mode = read_be32(memory, address + 0x30, pc);
    const uint32_t surface_pitch = read_be32(memory, address + 0x3C, pc);

    // GX2Texture view fields + compMap + incoming register words.
    const uint32_t view_first_mip = read_be32(memory, address + 0x74, pc);
    const uint32_t view_num_mips = std::max<uint32_t>(
        1u, read_be32(memory, address + 0x78, pc));
    const uint32_t view_first_slice = read_be32(memory, address + 0x7C, pc);
    const uint32_t view_num_slices = std::max<uint32_t>(
        1u, read_be32(memory, address + 0x80, pc));
    const uint32_t comp_map = read_be32(memory, address + 0x84, pc);
    const uint32_t word6_in = read_be32(memory, address + 0x98, pc);

    const uint32_t hw_format = format & 0x3Fu;

    // Word 0: DIM, TILE_MODE, TILE_TYPE, PITCH, TEX_WIDTH.
    uint32_t pitch = surface_pitch;
    if (hw_format >= 49u && hw_format <= 53u) {  // FMT_BC1..FMT_BC5
        pitch *= 4u;
    }
    pitch = std::max<uint32_t>(pitch, 8u);
    const uint32_t tile_type = (use & (1u << 2)) ? 1u : 0u;  // DepthBuffer
    uint32_t word0 = 0;
    word0 = set_field(word0, dim & 0x7u, 0, 3);            // DIM
    word0 = set_field(word0, tile_mode & 0xFu, 3, 4);      // TILE_MODE
    word0 = set_field(word0, tile_type, 7, 1);             // TILE_TYPE
    word0 = set_field(word0, (pitch / 8u) - 1u, 8, 11);    // PITCH
    word0 = set_field(word0, width - 1u, 19, 13);          // TEX_WIDTH

    // Word 1: TEX_HEIGHT, TEX_DEPTH, DATA_FORMAT.
    uint32_t tex_depth = 0;
    if (dim == 3u) {  // TextureCube
        tex_depth = (depth / 6u) - 1u;
    } else if (dim == 2u || dim == 7u || dim == 5u || dim == 4u) {
        tex_depth = depth - 1u;  // 3D / 2DMSAAArray / 2DArray / 1DArray
    }
    uint32_t word1 = 0;
    word1 = set_field(word1, height - 1u, 0, 13);          // TEX_HEIGHT
    word1 = set_field(word1, tex_depth, 13, 13);           // TEX_DEPTH
    word1 = set_field(word1, hw_format, 26, 6);            // DATA_FORMAT

    // Word 4: component/number format, endian, dst-select, base level.
    const uint32_t format_comp = (format & 0x200u) ? 1u : 0u;  // SIGNED
    uint32_t num_format = 0;  // NORM
    if (format & 0x800u) {
        num_format = 2;  // SCALED
    } else if (format & 0x100u) {
        num_format = 1;  // INT
    }
    const uint32_t force_degamma = (format & 0x400u) ? 1u : 0u;
    // getSurfaceFormatEndian: Decaf gx2_format.cpp sSurfaceFormatData endian
    // column is 0 for every format -> SQ_ENDIAN::NONE.
    uint32_t word4 = 0;
    word4 = set_field(word4, format_comp, 0, 2);   // FORMAT_COMP_X
    word4 = set_field(word4, format_comp, 2, 2);   // FORMAT_COMP_Y
    word4 = set_field(word4, format_comp, 4, 2);   // FORMAT_COMP_Z
    word4 = set_field(word4, format_comp, 6, 2);   // FORMAT_COMP_W
    word4 = set_field(word4, num_format, 8, 2);    // NUM_FORMAT_ALL
    word4 = set_field(word4, force_degamma, 11, 1);  // FORCE_DEGAMMA
    word4 = set_field(word4, 2u, 14, 2);           // REQUEST_SIZE
    word4 = set_field(word4, (comp_map >> 24) & 0x7u, 16, 3);  // DST_SEL_X
    word4 = set_field(word4, (comp_map >> 16) & 0x7u, 19, 3);  // DST_SEL_Y
    word4 = set_field(word4, (comp_map >> 8) & 0x7u, 22, 3);   // DST_SEL_Z
    word4 = set_field(word4, comp_map & 0x7u, 25, 3);          // DST_SEL_W
    word4 = set_field(word4, view_first_mip & 0xFu, 28, 4);    // BASE_LEVEL

    // Word 5: level/array view range (fully determined, all 32 bits).
    uint32_t last_level = view_first_mip + view_num_mips - 1u;
    if (aa == 1u) {
        last_level = 1u;
    } else if (aa == 2u) {
        last_level = 2u;
    } else if (aa == 3u) {
        last_level = 3u;
    }
    uint32_t word5 = 0;
    word5 = set_field(word5, last_level & 0xFu, 0, 4);           // LAST_LEVEL
    word5 = set_field(word5, view_first_slice & 0x1FFFu, 4, 13); // BASE_ARRAY
    word5 = set_field(word5,
                      (view_first_slice + view_num_slices - 1u) & 0x1FFFu, 17,
                      13);                                        // LAST_ARRAY
    // YUV_CONV stays 0 (only set for a cube map with non-zero TEX_DEPTH).

    // Word 6: preserve the incoming bits outside the three written fields.
    constexpr uint32_t kWord6ClearMask =
        (0x7u << 2) | (0x7u << 5) | (0x3u << 30);
    uint32_t word6 = word6_in & ~kWord6ClearMask;
    word6 = set_field(word6, 4u, 2, 3);   // MAX_ANISO_RATIO
    word6 = set_field(word6, 7u, 5, 3);   // PERF_MODULATION
    word6 = set_field(word6, 2u, 30, 2);  // TYPE = VALID_TEXTURE
    // Clamped minimum view/surface fields (Decaf writes these when zero).
    write_be32(memory, address + 0x04, width, pc);
    write_be32(memory, address + 0x08, height, pc);
    write_be32(memory, address + 0x0C, depth, pc);
    write_be32(memory, address + 0x10, mip_levels, pc);
    write_be32(memory, address + 0x78, view_num_mips, pc);
    write_be32(memory, address + 0x80, view_num_slices, pc);

    // Register words (be2_val) at GX2Texture::regs (0x88).
    write_be32(memory, address + 0x88, word0, pc);
    write_be32(memory, address + 0x8C, word1, pc);
    write_be32(memory, address + 0x90, word4, pc);
    write_be32(memory, address + 0x94, word5, pc);
    write_be32(memory, address + 0x98, word6, pc);
    // csplazapre NWIIU_TEX_PRELOAD: announce the texture to the renderer.
    if (texpreload::mode() != 0) texpreload::feed().push(address);
}

// Source: Decaf gx2_sampler.cpp GX2InitSamplerClamping + latte_registers_sq.h
// SQ_TEX_SAMPLER_WORD0_N. Replaces the CLAMP_X/Y/Z fields (bits 0-2/3-5/6-8) of
// the existing GX2Sampler word0 with the three clamp-mode arguments, preserving
// every other bit. GX2TexClampMode maps 1:1 onto SQ_TEX_CLAMP.
void init_sampler_clamping(GuestMemory& memory, CPUContext& cpu) {
    const uint32_t sampler = cpu.gpr[3];
    const uint32_t clamp_x = cpu.gpr[4] & 0x7u;
    const uint32_t clamp_y = cpu.gpr[5] & 0x7u;
    const uint32_t clamp_z = cpu.gpr[6] & 0x7u;
    const uint32_t pc = cpu.pc;

    // Only word0 is touched; preflight it so the single write is atomic.
    memory.validate_range(sampler, 0x04, pc, MemoryAccess::write);
    uint32_t word0 = read_be32(memory, sampler + 0x00, pc);
    word0 &= ~0x1FFu;  // clear CLAMP_X/Y/Z
    word0 = set_field(word0, clamp_x, 0, 3);
    word0 = set_field(word0, clamp_y, 3, 3);
    word0 = set_field(word0, clamp_z, 6, 3);
    write_be32(memory, sampler + 0x00, word0, pc);
}

// Source: Decaf gx2_sampler.cpp GX2InitSamplerXYFilter + latte_registers_sq.h
// SQ_TEX_SAMPLER_WORD0_N. Replaces XY_MAG_FILTER (bits 9-11), XY_MIN_FILTER
// (bits 12-14) and MAX_ANISO_RATIO (bits 19-21) of word0, preserving all other
// bits. GX2 filter / aniso enums map 1:1 onto the SQ enums.
void init_sampler_xy_filter(GuestMemory& memory, CPUContext& cpu) {
    const uint32_t sampler = cpu.gpr[3];
    const uint32_t filter_mag = cpu.gpr[4] & 0x7u;
    const uint32_t filter_min = cpu.gpr[5] & 0x7u;
    const uint32_t max_aniso = cpu.gpr[6] & 0x7u;
    const uint32_t pc = cpu.pc;

    memory.validate_range(sampler, 0x04, pc, MemoryAccess::write);
    uint32_t word0 = read_be32(memory, sampler + 0x00, pc);
    word0 &= ~((0x7u << 9) | (0x7u << 12) | (0x7u << 19));
    word0 = set_field(word0, filter_mag, 9, 3);    // XY_MAG_FILTER
    word0 = set_field(word0, filter_min, 12, 3);   // XY_MIN_FILTER
    word0 = set_field(word0, max_aniso, 19, 3);    // MAX_ANISO_RATIO
    write_be32(memory, sampler + 0x00, word0, pc);
}

// Source: Decaf gx2_sampler.cpp GX2InitSamplerZMFilter + latte_registers_sq.h
// SQ_TEX_SAMPLER_WORD0_N. Replaces Z_FILTER (bits 15-16) and MIP_FILTER (bits
// 17-18) of word0, preserving all other bits.
void init_sampler_zm_filter(GuestMemory& memory, CPUContext& cpu) {
    const uint32_t sampler = cpu.gpr[3];
    const uint32_t filter_z = cpu.gpr[4] & 0x3u;
    const uint32_t filter_mip = cpu.gpr[5] & 0x3u;
    const uint32_t pc = cpu.pc;

    memory.validate_range(sampler, 0x04, pc, MemoryAccess::write);
    uint32_t word0 = read_be32(memory, sampler + 0x00, pc);
    word0 &= ~((0x3u << 15) | (0x3u << 17));
    word0 = set_field(word0, filter_z, 15, 2);    // Z_FILTER
    word0 = set_field(word0, filter_mip, 17, 2);  // MIP_FILTER
    write_be32(memory, sampler + 0x00, word0, pc);
}

// Source: Decaf gx2_sampler.cpp GX2InitSamplerLOD + latte_registers_sq.h
// SQ_TEX_SAMPLER_WORD1_N. The lodMin/lodMax/lodBias arguments arrive as floats
// (PPC FP ABI: fpr1-3), are clamped to [0,16]/[0,16]/[-32,32], and packed as
// cnl fixed-point: MIN_LOD/MAX_LOD as ufixed_4_6 (bits 0-9 / 10-19), LOD_BIAS
// as sfixed_1_5_6 (bits 20-31). cnl's native conversion truncates toward zero.
// These three fields cover all 32 bits, so word1 is fully rebuilt.
void init_sampler_lod(GuestMemory& memory, CPUContext& cpu) {
    const uint32_t sampler = cpu.gpr[3];
    const uint32_t pc = cpu.pc;
    const auto fp = [&cpu](size_t index) {
        return static_cast<float>(std::bit_cast<double>(cpu.fpr[index][0]));
    };
    float lod_min = std::min(std::max(fp(1), 0.0f), 16.0f);
    float lod_max = std::min(std::max(fp(2), 0.0f), 16.0f);
    float lod_bias = std::min(std::max(fp(3), -32.0f), 32.0f);

    const uint32_t min_lod =
        static_cast<uint32_t>(lod_min * 64.0f) & 0x3FFu;
    const uint32_t max_lod =
        static_cast<uint32_t>(lod_max * 64.0f) & 0x3FFu;
    const uint32_t lod_bias_bits =
        static_cast<uint32_t>(static_cast<int32_t>(lod_bias * 64.0f)) & 0xFFFu;

    memory.validate_range(sampler + 0x04, 0x04, pc, MemoryAccess::write);
    uint32_t word1 = 0;
    word1 = set_field(word1, min_lod, 0, 10);          // MIN_LOD
    word1 = set_field(word1, max_lod, 10, 10);         // MAX_LOD
    word1 = set_field(word1, lod_bias_bits, 20, 12);   // LOD_BIAS
    write_be32(memory, sampler + 0x04, word1, pc);
}

// Source: Decaf gx2_sampler.cpp GX2InitSamplerDepthCompare +
// latte_registers_sq.h SQ_TEX_SAMPLER_WORD0_N. Replaces DEPTH_COMPARE_FUNCTION
// (bits 26-28) of word0, preserving all other bits. GX2CompareFunction maps
// 1:1 onto REF_FUNC.
void init_sampler_depth_compare(GuestMemory& memory, CPUContext& cpu) {
    const uint32_t sampler = cpu.gpr[3];
    const uint32_t depth_compare = cpu.gpr[4] & 0x7u;
    const uint32_t pc = cpu.pc;

    memory.validate_range(sampler, 0x04, pc, MemoryAccess::write);
    uint32_t word0 = read_be32(memory, sampler + 0x00, pc);
    word0 &= ~(0x7u << 26);
    word0 = set_field(word0, depth_compare, 26, 3);  // DEPTH_COMPARE_FUNCTION
    write_be32(memory, sampler + 0x00, word0, pc);
}

// Source: Decaf gx2_sampler.cpp GX2InitSamplerBorderType +
// latte_registers_sq.h SQ_TEX_SAMPLER_WORD0_N. Replaces BORDER_COLOR_TYPE
// (bits 22-23) of word0, preserving all other bits. GX2TexBorderType maps 1:1
// onto SQ_TEX_BORDER_COLOR.
void init_sampler_border_type(GuestMemory& memory, CPUContext& cpu) {
    const uint32_t sampler = cpu.gpr[3];
    const uint32_t border_type = cpu.gpr[4] & 0x3u;
    const uint32_t pc = cpu.pc;

    memory.validate_range(sampler, 0x04, pc, MemoryAccess::write);
    uint32_t word0 = read_be32(memory, sampler + 0x00, pc);
    word0 &= ~(0x3u << 22);
    word0 = set_field(word0, border_type, 22, 2);  // BORDER_COLOR_TYPE
    write_be32(memory, sampler + 0x00, word0, pc);
}

Gx2State parse_init(GuestMemory& memory, uint32_t attributes, uint32_t pc) {
    Gx2State pending;
    pending.command_buffer_size = kDefaultCommandBufferSize;
    pending.app_io_stack_size = kDefaultAppIoStackSize;

    for (uint32_t cursor = attributes; cursor != 0;) {
        const auto id = memory.read32(cursor, pc);
        if (id == 0) {
            break;
        }
        const auto value = memory.read32(cursor + 4, pc);
        switch (id) {
        case 1:
            pending.command_buffer_base = value;
            break;
        case 2:
            pending.command_buffer_size = value;
            break;
        case 7:
            pending.argc = value;
            break;
        case 8:
            pending.argv = value;
            break;
        case 9:
            pending.profile_mode = value;
            break;
        case 10:
            pending.toss_stage = value;
            break;
        case 11:
            pending.app_io_stack_size = value;
            break;
        default:
            break;
        }
        cursor += 8;
    }

    if (pending.command_buffer_size < kMinimumCommandBufferSize) {
        pending.command_buffer_size = kMinimumCommandBufferSize;
    }
    const auto base = static_cast<uint64_t>(pending.command_buffer_base);
    const auto size = static_cast<uint64_t>(pending.command_buffer_size);
    const auto stack_size = static_cast<uint64_t>(pending.app_io_stack_size);
    if (pending.command_buffer_base == 0 || stack_size > size ||
        base + size > 0x100000000ull) {
        throw GuestFault("invalid GX2 command buffer pool",
                         pending.command_buffer_base,
                         pending.command_buffer_size, pc,
                         MemoryAccess::write);
    }
    memory.validate_range(pending.command_buffer_base,
                          pending.command_buffer_size, pc,
                          MemoryAccess::write);

    const auto unaligned_stack = base + size - stack_size;
    const auto stack_base = (unaligned_stack + 63u) & ~uint64_t{63u};
    const auto end = base + size;
    if (stack_base > end) {
        throw GuestFault("invalid GX2 AppIo stack",
                         pending.command_buffer_base,
                         pending.command_buffer_size, pc,
                         MemoryAccess::write);
    }
    pending.app_io_stack_base = static_cast<uint32_t>(stack_base);
    pending.app_io_stack_size = static_cast<uint32_t>(end - stack_base);
    pending.command_buffer_size =
        static_cast<uint32_t>(stack_base - base);

    pending.initialized = true;
    pending.main_core_id = 1;
    pending.events_initialized = true;
    pending.flip_callback_installed = true;
    pending.command_buffer_pool_initialized = true;
    apply_default_state(pending);
    pending.flush_count = 1;
    return pending;
}
} // namespace

Gx2Runtime::Gx2Runtime(ExecutionImage& image) : memory_(image.memory) {
    // Read per runtime (not cached) so tests can run both forms in one process.
    stack_arg_offset_ = parse_stack_arg_offset(std::getenv("NWIIU_EABI_STACK_ARGS"));
    const char* prepared = NWII_CACHED_GETENV("NWIIU_PREPARED_DL");
    prepared_replay_ = prepared != nullptr && prepared[0] == '1';
    prepared_replay_trace_ = NWII_CACHED_GETENV("NWIIU_PREPARED_DL_STATS") != nullptr;
    if (const char* control = NWII_CACHED_GETENV("NWIIU_PREPARED_DL_CONTROL_FILE"))
        prepared_replay_control_ = control;
    // Preserve the original handlers' optional diagnostics, including reads
    // performed by uniform tracing. No per-command environment lookup.
    prepared_replay_diagnostics_ =
        NWII_CACHED_GETENV("NWIIU_UNIFORM_TRACE") != nullptr ||
        NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr ||
        NWII_CACHED_GETENV("NWIIU_SHADER_SET_TRACE") != nullptr ||
        NWII_CACHED_GETENV("NWIIU_ALPHA_LOG_FROM") != nullptr;
    const char* scratch = NWII_CACHED_GETENV("NWIIU_DL_INDEX_SCRATCH");
    transient_indices_ = scratch != nullptr && scratch[0] == '1';
    // Reuse part of the existing mapping; retain the stack-argument page.
    if (transient_indices_) replay_data_cursor_ += 16u << 20;
    try {
        memory_.validate_range(kDisplayListReplayScratch,
                               kDisplayListReplayScratchSize, 0,
                               MemoryAccess::write);
    } catch (const GuestFault&) {
        memory_.map(kDisplayListReplayScratch, kDisplayListReplayScratchSize,
                    {true, true, false});
    }
    // Startup log: where the switch value came from (profile rows are applied
    // with setenv(..., 0) by a constructor, so "set but not preset" = profile).
    std::fprintf(stderr, "dl-arena: fast=%d (%s)\n", dl_arena_fast() ? 1 : 0,
                 g_dl_arena_env_preset ? "env"
                 : std::getenv("NWIIU_DL_ARENA_FAST") != nullptr ? "profile" : "default");
}

bool Gx2Runtime::copy_scan_buffer(uint32_t target,
                                  std::span<uint8_t> output) const {
    const Gx2ScanBufferState* scan =
        target == 1 ? &state_.tv_scan_buffer
                    : target == 4 ? &state_.drc_scan_buffer : nullptr;
    if (scan == nullptr || !scan->valid ||
        output.size() !=
            static_cast<std::size_t>(scan->width) * scan->height * 4) {
        return false;
    }
    const std::size_t row_size = static_cast<std::size_t>(scan->width) * 4;
    for (uint32_t y = 0; y < scan->height; ++y) {
        memory_.read_bytes(
            scan->address + y * scan->pitch * 4,
            output.subspan(static_cast<std::size_t>(y) * row_size, row_size),
            0);
    }
    return true;
}

void Gx2Runtime::copy_color_buffer_to_scan(
    uint32_t descriptor, const Gx2ScanBufferState& scan, uint32_t pc,
    int scan_target) {
    if (!scan.valid) {
        throw GuestFault("GX2 scan target is not configured", descriptor,
                         kColorBufferSize, pc, MemoryAccess::read);
    }
    const uint32_t width = read_be32(memory_, descriptor + 0x04, pc);
    const uint32_t height = read_be32(memory_, descriptor + 0x08, pc);
    const uint32_t format =
        read_be32(memory_, descriptor + 0x14, pc) & 0x3Fu;
    const uint32_t aa = read_be32(memory_, descriptor + 0x18, pc);
    const uint32_t image_size = read_be32(memory_, descriptor + 0x20, pc);
    const uint32_t image = read_be32(memory_, descriptor + 0x24, pc);
    const uint32_t mode = read_be32(memory_, descriptor + 0x30, pc);
    const uint32_t swizzle = read_be32(memory_, descriptor + 0x34, pc);
    const uint32_t pitch = read_be32(memory_, descriptor + 0x3C, pc);
    if (width == 0 || height == 0 || pitch < width ||
        (format != 0x16 && format != 0x19 && format != 0x1A) || aa != 0 ||
        !supported_surface_mode(mode) || image == 0 || image_size < 4) {
        throw GuestFault("unsupported GX2 color scan-copy surface: width=" +
                             std::to_string(width) + " height=" +
                             std::to_string(height) + " format=" +
                             std::to_string(format) + " aa=" +
                             std::to_string(aa) + " mode=" +
                             std::to_string(mode) + " swizzle=" +
                             std::to_string(swizzle) + " pitch=" +
                             std::to_string(pitch) + " image=" +
                             std::to_string(image) + " image_size=" +
                             std::to_string(image_size),
                         descriptor, kColorBufferSize, pc,
                         MemoryAccess::read);
    }
    memory_.validate_range(image, image_size, pc, MemoryAccess::read);
    const uint64_t scan_size =
        static_cast<uint64_t>(scan.pitch) * scan.height * 4;
    if (scan.pitch < scan.width || scan_size > scan.size) {
        throw GuestFault("invalid GX2 scan-buffer layout", scan.address,
                         scan.size, pc, MemoryAccess::write);
    }

    // pmspeed2 NWIIU_SCAN_COPY_TABLE=1: the per-pixel tiling arithmetic
    // (surface_pixel_offset) is identical every frame for one surface/scan
    // layout, so it is computed once into an offset table.
    static const bool copy_table_on =
        NWII_CACHED_GETENV("NWIIU_SCAN_COPY_TABLE") != nullptr;
    if (copy_table_on) {
        const ScanKey key{width, height, pitch,      mode,       swizzle,
                          scan.width, scan.height, scan.pitch, image_size, 1};
        std::shared_ptr<const std::vector<uint32_t>> table;
        for (const auto& entry : scan_tables_) {
            if (entry.second != nullptr && entry.first == key &&
                !entry.second->empty()) {
                table = entry.second;
            }
        }
        if (table == nullptr) {
            auto built = std::make_shared<std::vector<uint32_t>>(
                static_cast<std::size_t>(scan.width) * scan.height, 0);
            for (uint32_t y = 0; y < scan.height; ++y) {
                const uint32_t source_y = static_cast<uint32_t>(
                    static_cast<uint64_t>(height) * y / scan.height);
                for (uint32_t x = 0; x < scan.width; ++x) {
                    const uint32_t source_x = static_cast<uint32_t>(
                        static_cast<uint64_t>(width) * x / scan.width);
                    const uint32_t source_offset = surface_pixel_offset(
                        source_x, source_y, pitch, mode, swizzle, 4);
                    if (source_offset > image_size - 4) {
                        for (auto& entry : scan_tables_) {
                            entry.second.reset();
                        }
                        throw GuestFault(
                            "invalid GX2 color surface image size", image,
                            image_size, pc, MemoryAccess::read);
                    }
                    (*built)[static_cast<std::size_t>(y) * scan.width + x] =
                        source_offset;
                }
            }
            scan_tables_[scan_tables_next_] = {key, built};
            scan_tables_next_ ^= 1;
            table = built;
        }
        // pmgmem NWIIU_SCAN_GUEST_LAZY=1: every check above (descriptor,
        // ranges, layout, table / image-size fault) already ran; only the
        // read + de-tile + write of the whole image is deferred. A newer copy
        // to the same target replaces the pending one (it rewrites the same
        // pitch*height*4 area completely).
        if (scan_guest_lazy_level() >= 1 && !async_render_ && scan_target >= 0 &&
            !lazy_scan_sticky_[scan_target]) {
            memory_.validate_range(scan.address,
                                   static_cast<uint32_t>(scan_size), pc,
                                   MemoryAccess::write);
            auto& pending = lazy_scan_[scan_target];
            pending.active = true;
            pending.image = image;
            pending.image_size = image_size;
            pending.bgra = format == 0x19;
            pending.scan = scan;
            pending.table = std::move(table);
            pending.pc = pc;
            ++lazy_scan_deferred_;
            return;
        }
        apply_scan_copy(image, image_size, scan, format == 0x19, *table, pc);
        return;
    }
    surface_scratch_.resize(image_size);
    memory_.read_bytes(image, surface_scratch_, pc);
    scan_scratch_.assign(static_cast<std::size_t>(scan_size), 0);
    for (uint32_t y = 0; y < scan.height; ++y) {
        const uint32_t source_y =
            static_cast<uint32_t>(static_cast<uint64_t>(height) * y /
                                  scan.height);
        for (uint32_t x = 0; x < scan.width; ++x) {
            const uint32_t source_x =
                static_cast<uint32_t>(static_cast<uint64_t>(width) * x /
                                      scan.width);
            const uint32_t source_offset = surface_pixel_offset(
                source_x, source_y, pitch, mode, swizzle, 4);
            if (source_offset > image_size - 4) {
                throw GuestFault("invalid GX2 color surface image size", image,
                                 image_size, pc, MemoryAccess::read);
            }
            const std::size_t destination =
                (static_cast<std::size_t>(y) * scan.pitch + x) * 4;
            if (format == 0x19) {
                scan_scratch_[destination] =
                    surface_scratch_[source_offset + 2];
                scan_scratch_[destination + 1] =
                    surface_scratch_[source_offset + 1];
                scan_scratch_[destination + 2] =
                    surface_scratch_[source_offset];
                scan_scratch_[destination + 3] =
                    surface_scratch_[source_offset + 3];
            } else {
                std::copy_n(surface_scratch_.data() + source_offset, 4,
                            scan_scratch_.data() + destination);
            }
        }
    }
    memory_.write_bytes(scan.address, scan_scratch_, pc);
}


void Gx2Runtime::apply_scan_copy(uint32_t image, uint32_t image_size,
                                 const Gx2ScanBufferState& scan, bool bgra,
                                 const std::vector<uint32_t>& table,
                                 uint32_t pc) {
    const uint64_t scan_size =
        static_cast<uint64_t>(scan.pitch) * scan.height * 4;
    // heapscan NWIIU_SCAN_COPY_FAST=1: de-tile straight from the guest image
    // into the guest scan buffer (no read copy, no zeroed scratch, no write
    // copy), in row bands on the worker pool. Same validation order (read,
    // then write) and the same bytes; falls back when the two ranges overlap,
    // the memory has no arena, or a memory write trace is on.
    static const bool traces = std::getenv("NWIIU_CS_SYNC_TRACE") != nullptr ||
                               std::getenv("NWIIU_COLOR_TABLE_TRACE") != nullptr ||
                               std::getenv("NWIIU_FS_TRACE") != nullptr ||
                               std::getenv("NWIIU_POOL_TRACE") != nullptr ||
                               std::getenv("NWIIU_MATRIX_TRACE") != nullptr;
    const bool overlap = uint64_t{image} < uint64_t{scan.address} + scan_size &&
                         uint64_t{scan.address} < uint64_t{image} + image_size;
    if (scan_copy_fast_on() && !traces && !overlap && memory_.has_arena() &&
        scan_size <= 0xFFFFFFFFull) {
        const uint8_t* src =
            memory_.checked_span(image, image_size, pc, MemoryAccess::read);
        uint8_t* dst = memory_.checked_span(
            scan.address, static_cast<uint32_t>(scan_size), pc, MemoryAccess::write);
        if (src != nullptr && dst != nullptr) {
            memory_.mark_written(scan.address, static_cast<uint32_t>(scan_size));
            scan_apply_offsets_parallel(table.data(), src, dst, scan.width,
                                        scan.height, scan.pitch, bgra,
                                        kScanCopyBands);
            ++scan_copy_fast_count_;
            return;
        }
    }
    surface_scratch_.resize(image_size);
    memory_.read_bytes(image, surface_scratch_, pc);
    scan_scratch_.assign(static_cast<std::size_t>(scan_size), 0);
    scan_apply_offsets(table.data(), surface_scratch_.data(),
                       scan_scratch_.data(), scan.width, scan.height,
                       scan.pitch, bgra);
    memory_.write_bytes(scan.address, scan_scratch_, pc);
}

int Gx2Runtime::scan_guest_lazy_level() {
    static const int level = [] {
        const char* value = NWII_CACHED_GETENV("NWIIU_SCAN_GUEST_LAZY");
        return value == nullptr ? 0 : std::atoi(value);
    }();
    return level;
}

void Gx2Runtime::flush_lazy_scan_target(int index) {
    auto& pending = lazy_scan_[index];
    if (!pending.active) {
        return;
    }
    pending.active = false;
    ++lazy_scan_flushes_;
    apply_scan_copy(pending.image, pending.image_size, pending.scan,
                    pending.bgra, *pending.table, pending.pc);
    pending.table.reset();
}

void Gx2Runtime::flush_lazy_scan_all() {
    flush_lazy_scan_target(0);
    flush_lazy_scan_target(1);
}

void Gx2Runtime::flush_lazy_scan_overlapping(uint32_t address, uint32_t size) {
    const auto overlaps = [&](uint32_t base, uint64_t length) {
        return static_cast<uint64_t>(address) < base + length &&
               base < static_cast<uint64_t>(address) + size;
    };
    for (int index = 0; index < 2; ++index) {
        const auto& pending = lazy_scan_[index];
        if (pending.active &&
            (overlaps(pending.image, pending.image_size) ||
             overlaps(pending.scan.address,
                      static_cast<uint64_t>(pending.scan.pitch) *
                          pending.scan.height * 4))) {
            flush_lazy_scan_target(index);
        }
    }
}

Gx2DisplayListContext& Gx2Runtime::current_display_list() {
    const uint32_t core = machine_ == nullptr ? 0 : machine_->current_core_id();
    return state_.display_lists[core];
}

namespace {
// pmfix F4: NWIIU_STATE_REGS=1 decodes the Reg-struct state setters.
bool state_regs_on() {
    static const bool on =
        state_regs_enabled(NWII_CACHED_GETENV("NWIIU_STATE_REGS"));
    return on;
}
// NWIIU_PACE_VSYNC_SLEEP=1: paced vsync waits and flip waits block the guest
// thread instead of the host thread (see GX2WaitForVsync / SwapScanBuffers).
bool pace_vsync_sleep() {
    static const bool on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_PACE_VSYNC_SLEEP");
        return v != nullptr && v[0] == '1';
    }();
    return on;
}
}  // namespace

uint32_t Gx2Runtime::register_display_list_handler(std::string name,
                                                   HleHandler handler) {
    const auto prepared =
        !registering_builtin_handlers_ ? PreparedCommand::generic
        : name == "GX2SetVertexShader" ? PreparedCommand::vertex_shader
        : name == "GX2SetPixelShader" ? PreparedCommand::pixel_shader
        : name == "GX2SetFetchShader" ? PreparedCommand::fetch_shader
        : name == "GX2SetVertexUniformReg" ? PreparedCommand::vertex_uniforms
        : name == "GX2SetPixelUniformReg" ? PreparedCommand::pixel_uniforms
        : name == "GX2SetVertexUniformBlock" ? PreparedCommand::vertex_block
        : name == "GX2SetPixelUniformBlock" ? PreparedCommand::pixel_block
        : name == "GX2SetVertexTexture" ? PreparedCommand::vertex_texture
        : name == "GX2SetPixelTexture" ? PreparedCommand::pixel_texture
        : name == "GX2SetAttribBuffer" ? PreparedCommand::attrib_buffer
        : PreparedCommand::generic;
    display_list_prepared_commands_.push_back(prepared);
    display_list_stack_words_.push_back(
        name == "GX2SetDepthStencilControl" ? 5
        : name == "GX2SetPolygonControl"    ? 1
                                             : 0);
    display_list_payload_bytes_.push_back(
        name == "GX2SetPixelTexture" ||
                name == "GX2SetColorBuffer" ||
                name == "GX2SetColorBufferRegs"
            ? kTextureSize
        : (name == "GX2SetBlendControlReg" || name == "GX2SetColorControlReg")
            ? 8u
        : (state_regs_on() && (name == "GX2SetDepthStencilControlReg" ||
                               name == "GX2SetPolygonControlReg"))
            ? 4u
        : (state_regs_on() && (name == "GX2SetAlphaTestReg" ||
                               name == "GX2SetStencilMaskReg"))
            ? 8u
        // wwhd4 NWIIU_POLY_OFFSET: the register words as recorded
        : (poly_offset_enabled() && name == "GX2SetPolygonOffsetReg") ? 20u
            // wwhd4 NWIIU_DL_DEPTH_VIEW: the depth buffer (its view slice)
            // as it was when the command was recorded
            : dl_depth_payload_bytes(dl_depth_view_enabled(),
                                     name == "GX2SetDepthBuffer" ||
                                         name == "GX2ClearDepthStencilEx",
                                     kDepthBufferSize));
    display_list_payload_arg_.push_back(
        name == "GX2DrawIndexedEx" ? PayloadArg::indices_r6
        : (name == "GX2SetVertexUniformReg" || name == "GX2SetPixelUniformReg")
            ? PayloadArg::uniforms_r5
        : name == "GX2CopySurface" ? PayloadArg::surface_pair_r3_r6
            : PayloadArg::r3);
    display_list_handler_names_.push_back(std::move(name));
    display_list_handlers_.push_back(std::move(handler));
    return static_cast<uint32_t>(display_list_handlers_.size());
}

uint32_t Gx2Runtime::display_list_index(std::string_view name) {
    if (const auto it = display_list_index_by_name_.find(name);
        it != display_list_index_by_name_.end()) {
        return it->second;
    }
    // First registered handler of that name, as the linear searches pick.
    // Only hits are cached: a handler registered later is still found.
    for (size_t index = 0; index < display_list_handler_names_.size(); ++index) {
        if (display_list_handler_names_[index] == name) {
            const auto value = static_cast<uint32_t>(index + 1);
            display_list_index_by_name_.emplace(std::string(name), value);
            return value;
        }
    }
    return 0;
}

bool Gx2Runtime::record_display_list_command(uint32_t command,
                                             const CPUContext& cpu) {
    auto& display_list = current_display_list();
    if (!display_list.active) {
        return false;
    }
    const uint32_t stack_words =
        display_list_stack_words_[command - 1];
    const uint32_t payload = display_list_payload_bytes_[command - 1];
    const uint32_t command_size = kDisplayListCommandTokenSize;
    if (display_list.size > display_list.capacity ||
        display_list.capacity - display_list.size < command_size) {
        std::fprintf(stderr,
                     "DL_CAPACITY address=%08X capacity=%08X used=%08X "
                     "command=%u name=%s core=%u pc=%08X\n",
                     display_list.address, display_list.capacity,
                     display_list.size, command,
                     display_list_handler_names_[command - 1].c_str(),
                     machine_ == nullptr ? 0 : machine_->current_core_id(),
                     cpu.pc);
        throw GuestFault("GX2 display list capacity exceeded",
                         display_list.address + display_list.size,
                         command_size, cpu.pc, MemoryAccess::write);
    }

    if (NWII_CACHED_GETENV("NWIIU_DL_NAMES") != nullptr) {
        std::fprintf(stderr, "DLREC %s r3=%08X r4=%08X r5=%08X lr=%08X\n",
                     display_list_handler_names_[command - 1].c_str(),
                     cpu.gpr[3], cpu.gpr[4], cpu.gpr[5], cpu.lr);
    }
    RecordedDisplayListCommand recorded;
    recorded.command = command;
    for (uint32_t index = 0; index < 8; ++index) {
        recorded.gpr[index] = cpu.gpr[3 + index];
        recorded.fpr[index] = cpu.fpr[1 + index][0];
    }
    const uint32_t stack = cpu.gpr[1] + stack_arg_offset_;
    for (uint32_t index = 0; index < stack_words; ++index) {
        recorded.stack[index] =
            memory_.read32(stack + index * 4, cpu.pc);
    }
    uint32_t data_source = 0;
    uint32_t data_size = 0;
    const auto& name = display_list_handler_names_[command - 1];
    // gx2lean record: the payload kind is precomputed per command (same
    // classification as the name compares below).
    const bool lean_record = gx2lean::on(gx2lean::kRecord);
    const PayloadArg payload_arg = display_list_payload_arg_[command - 1];
    if (payload_arg == PayloadArg::surface_pair_r3_r6) {
        // The application can reuse temporary GX2Surface descriptors while
        // the recorded copy must continue to refer to the two original images.
        recorded.data.resize(2u * kCopySurfaceReplayStride);
        auto data = std::span<uint8_t>(recorded.data);
        memory_.read_bytes(cpu.gpr[3], data.first(kCopySurfaceDescriptorSize), cpu.pc);
        memory_.read_bytes(cpu.gpr[6], data.subspan(kCopySurfaceReplayStride,
                                                   kCopySurfaceDescriptorSize), cpu.pc);
    } else if (lean_record ? payload_arg == PayloadArg::indices_r6
                    : name == "GX2DrawIndexedEx") {
        const uint32_t index_size =
            cpu.gpr[5] == 0 || cpu.gpr[5] == 4 ? 2u : 4u;
        const uint64_t bytes =
            static_cast<uint64_t>(cpu.gpr[4]) * index_size;
        if (bytes > std::numeric_limits<uint32_t>::max()) {
            throw GuestFault("GX2 display list index data is too large",
                             cpu.gpr[6], cpu.gpr[4], cpu.pc,
                             MemoryAccess::read);
        }
        data_source = cpu.gpr[6];
        data_size = static_cast<uint32_t>(bytes);
    } else if (lean_record ? payload_arg == PayloadArg::uniforms_r5
                           : (name == "GX2SetVertexUniformReg" ||
                              name == "GX2SetPixelUniformReg")) {
        if (cpu.gpr[4] > std::numeric_limits<uint32_t>::max() / 4) {
            throw GuestFault("GX2 display list uniform data is too large",
                             cpu.gpr[5], cpu.gpr[4], cpu.pc,
                             MemoryAccess::read);
        }
        data_source = cpu.gpr[5];
        data_size = cpu.gpr[4] * 4;
        if (NWII_CACHED_GETENV("NWIIU_UNIFORM_TRACE") != nullptr &&
            name == "GX2SetVertexUniformReg" &&
            cpu.gpr[3] < 20 && cpu.gpr[3] + cpu.gpr[4] > 12) {
            std::fprintf(stderr,
                         "VS-RECORD pc=%08X lr=%08X data=%08X "
                         "offset=%u count=%u\n",
                         cpu.pc, cpu.lr, cpu.gpr[5], cpu.gpr[3], cpu.gpr[4]);
        }
    } else if (payload != 0 && cpu.gpr[3] != 0) {
        data_source = cpu.gpr[3];
        data_size = payload;
    }
    if (data_size != 0) {
        recorded.data.resize(data_size);
        memory_.read_bytes(data_source, recorded.data, cpu.pc);
    }

    const uint32_t core =
        machine_ == nullptr ? 0 : machine_->current_core_id();
    recording_display_lists_[core].push_back(std::move(recorded));
    display_list.size += command_size;
    return true;
}

bool Gx2Runtime::replay_block_is_bound(uint32_t address, uint32_t capacity) const {
    const auto contains = [=](uint32_t pointer) {
        return capacity != 0 && pointer != 0 &&
               uint64_t{pointer} < uint64_t{address} + capacity &&
               uint64_t{address} < uint64_t{pointer} + kTextureSize;
    };
    // Texture and colour setters retain descriptor addresses, not their bytes.
    // A list's last replay can be old while draws still consume these bindings.
    for (const auto pointer : state_.pixel_texture_addresses)
        if (contains(pointer)) return true;
    for (const auto pointer : state_.vertex_texture_addresses)
        if (contains(pointer)) return true;
    for (const auto& buffer : state_.color_buffers)
        if (buffer.valid && contains(buffer.args[0])) return true;
    // wwhd4 NWIIU_DL_DEPTH_VIEW: a replayed depth buffer copy stays bound too
    if (contains(state_.depth_buffer_address)) return true;
    return false;
}

// csrender stage 2b: the guest-RAM half of GX2CopySurface /
// GX2ConvertDepthBufferToTextureSurface / GX2ClearColor(BuffersEx) for a
// request the render thread did not handle after the guest had moved on.
// Descriptors come from the by-value copies; the sub-resource word is the
// OR of the call's mip / slice arguments (the fallbacks require all 0).
bool Gx2Runtime::apply_surface_fallback(
    const Gx2SurfaceOp& op, const std::array<Gx2DescriptorCopy, 2>& descriptors) {
    DescriptorOverlayMemory memory{memory_, descriptors};
    switch (op.kind) {
    case Gx2SurfaceOp::Kind::copy:
        copy_surface_values(memory, op.a, op.b, {op.sub_resource_args, 0, 0, 0, 0},
                            op.pc, op.sub_resource_args == 0);
        return true;
    case Gx2SurfaceOp::Kind::copy_depth:
        convert_depth_values(memory, op.a, op.b, op.sub_resource_args, 0, op.pc);
        return true;
    case Gx2SurfaceOp::Kind::clear:
        clear_color_surface(memory, op.a, op.color, op.pc);
        return true;
    case Gx2SurfaceOp::Kind::invalidate:
        return false;
    }
    return false;
}

// csrender F5: with a live-read render thread a released block may still be
// read by queued draws. It is quarantined with the ticket of the commands
// submitted so far and only becomes reusable once those are executed, so a
// reused block never needs a fence on the hot path.
void Gx2Runtime::free_replay_block(uint32_t capacity, uint32_t address) {
    if (render_live_) {
        replay_quarantine_.push_back({live_ticket_(), capacity, address});
    } else {
        arena_add_free(capacity, address);
    }
}

namespace {
// NWIIU_DL_SLOW: time spent in the arena-exhaustion path of one replay.
struct ArenaDiag {
    uint64_t retire_ns{}, coalesce_ns{}, pressure_ns{}, quarantine_ns{};
    uint32_t exhausted{}, coalesces{};
    uint64_t free_blocks{}, lists{};
};
thread_local ArenaDiag g_arena_diag;
bool dl_slow_enabled() {
    static const bool on =
        dlslow::parse_threshold_ms(NWII_CACHED_GETENV("NWIIU_DL_SLOW")) >= 0.0;
    return on;
}
struct ArenaTimer {
    uint64_t* acc;
    std::chrono::steady_clock::time_point t0{};
    explicit ArenaTimer(uint64_t& a) : acc(dl_slow_enabled() ? &a : nullptr) {
        if (acc) t0 = std::chrono::steady_clock::now();
    }
    ~ArenaTimer() {
        if (acc)
            *acc += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - t0).count());
    }
};
}  // namespace

bool Gx2Runtime::dl_arena_fast() {
    static const bool on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_DL_ARENA_FAST");
        return v != nullptr && v[0] == '1';
    }();
    return on;
}

// Moves quarantined blocks whose commands are executed to the free list.
// wait = block until all of them are (arena pressure only).
void Gx2Runtime::flush_replay_quarantine(bool wait) {
    if (replay_quarantine_.empty()) return;
    if (wait && render_live_) {
        live_wait_(replay_quarantine_.back().ticket, rthread::kFenceBlockReuse);
    }
    const uint64_t done = render_live_ && !wait ? live_completed_()
                                                : ~uint64_t{0};
    size_t kept = 0;
    for (const auto& block : replay_quarantine_) {
        if (block.ticket <= done) {
            arena_add_free(block.capacity, block.address);
        } else {
            replay_quarantine_[kept++] = block;
        }
    }
    replay_quarantine_.resize(kept);
}

void Gx2Runtime::release_replay_block(uint32_t address, uint32_t capacity) {
    if (capacity == 0) return;
    if (replay_block_is_bound(address, capacity)) {
        retained_replay_blocks_.emplace_back(address, capacity);
    } else {
        free_replay_block(capacity, address);
    }
}

void Gx2Runtime::release_unbound_replay_blocks() {
    for (auto it = retained_replay_blocks_.begin(); it != retained_replay_blocks_.end();) {
        if (!replay_block_is_bound(it->first, it->second)) {
            free_replay_block(it->second, it->first);
            it = retained_replay_blocks_.erase(it);
        } else {
            ++it;
        }
    }
}

void Gx2Runtime::retire_stale_display_lists() {
    if (state_.swap_count - last_display_list_gc_swap_ < 120) return;
    last_display_list_gc_swap_ = state_.swap_count;
    struct RetireReport {
        Gx2Runtime* self;
        std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        size_t lists_total;
        ~RetireReport() {
            if (!dl_slow_enabled()) return;
            const double ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t0).count();
            if (ms >= 1.0)
                std::fprintf(stderr, "DL-RETIRE swap=%u ms=%.3f lists=%zu free_blocks=%zu\n",
                             self->state_.swap_count, ms, lists_total,
                             self->arena_free_count());
        }
    } retire_report{this, std::chrono::steady_clock::now(), recorded_display_lists_.size()};
    release_unbound_replay_blocks();
    // Idle lists give back their arena block but stay callable; host copies
    // are dropped only over budget (display_list_retire.h).
    std::vector<std::map<uint32_t, RecordedDisplayList>::iterator> lists;
    std::vector<dlretire::Entry> entries;
    lists.reserve(recorded_display_lists_.size());
    entries.reserve(recorded_display_lists_.size());
    const bool fast_arena = dl_arena_fast();
    dlarena::BoundRanges bound_ranges(kTextureSize);
    if (fast_arena) {
        // same bindings replay_block_is_bound reads, gathered once per scan
        for (const auto pointer : state_.pixel_texture_addresses) bound_ranges.add(pointer);
        for (const auto pointer : state_.vertex_texture_addresses) bound_ranges.add(pointer);
        for (const auto& buffer : state_.color_buffers)
            if (buffer.valid) bound_ranges.add(buffer.args[0]);
        bound_ranges.add(state_.depth_buffer_address);  // wwhd4 NWIIU_DL_DEPTH_VIEW
    }
    for (auto it = recorded_display_lists_.begin();
         it != recorded_display_lists_.end(); ++it) {
        if ((fast_arena
                 ? bound_ranges.bound(it->second.replay_address, it->second.replay_capacity)
                 : replay_block_is_bound(it->second.replay_address, it->second.replay_capacity)) ||
            std::find(active_replay_lists_.begin(), active_replay_lists_.end(), it->first) !=
                active_replay_lists_.end()) continue;
        lists.push_back(it);
        entries.push_back({it->second.last_used,
                           uint64_t{it->second.payload_size} +
                               it->second.commands.size() *
                                   sizeof(RecordedDisplayListCommand),
                           it->second.replay_capacity != 0});
    }
    const auto plan = dlretire::plan(entries, state_.swap_count);
    const auto give_back = [&](RecordedDisplayList& list) {
        if (list.replay_capacity != 0) {
            free_replay_block(list.replay_capacity,
                                        list.replay_address);
        }
        list.replay_capacity = 0;
        list.replay_address = 0;
    };
    if (fast_arena && !render_live_) {
        // one sorted pass over the returned blocks instead of one map insert each
        std::vector<dlarena::FreeArena::Block> returned;
        returned.reserve(plan.release.size() + plan.erase.size());
        const auto collect = [&](RecordedDisplayList& list) {
            if (list.replay_capacity != 0)
                returned.push_back({list.replay_address, list.replay_capacity});
            list.replay_capacity = 0;
            list.replay_address = 0;
        };
        for (const size_t i : plan.release) collect(lists[i]->second);
        for (const size_t i : plan.erase) {
            collect(lists[i]->second);
            recorded_display_lists_.erase(lists[i]);
        }
        fast_free_.add_bulk(returned);
        return;
    }
    for (const size_t i : plan.release) give_back(lists[i]->second);
    for (const size_t i : plan.erase) {
        give_back(lists[i]->second);
        recorded_display_lists_.erase(lists[i]);
    }
}

size_t Gx2Runtime::release_display_list_blocks_under_pressure(uint32_t skip_list) {
    const size_t retained_before = retained_replay_blocks_.size();
    release_unbound_replay_blocks();
    const size_t retained_released = retained_before - retained_replay_blocks_.size();
    std::vector<std::map<uint32_t, RecordedDisplayList>::iterator> lists;
    std::vector<dlretire::Entry> entries;
    lists.reserve(recorded_display_lists_.size());
    entries.reserve(recorded_display_lists_.size());
    for (auto it = recorded_display_lists_.begin();
         it != recorded_display_lists_.end(); ++it) {
        // The list being recorded already returned its old block; its map
        // entry still names it until the new recording is stored.
        if (it->first == skip_list ||
            replay_block_is_bound(it->second.replay_address, it->second.replay_capacity) ||
            std::find(active_replay_lists_.begin(), active_replay_lists_.end(), it->first) !=
                active_replay_lists_.end()) continue;
        lists.push_back(it);
        entries.push_back({it->second.last_used, 0,
                           it->second.replay_capacity != 0});
    }
    const auto release = dlretire::pressure_release(entries, state_.swap_count);
    for (const size_t i : release) {
        RecordedDisplayList& list = lists[i]->second;
        free_replay_block(list.replay_capacity, list.replay_address);
        list.replay_capacity = 0;
        list.replay_address = 0;
    }
    if (!release.empty()) {  // rare: only when the arena is exhausted
        std::fprintf(stderr, "DL-ARENA pressure: released=%zu swap=%u\n",
                     release.size(), state_.swap_count);
    }
    return release.size() + retained_released;
}

void Gx2Runtime::report_replay_arena(bool failure, uint32_t failed_list) {
    static const bool enabled =
        NWII_CACHED_GETENV("NWIIU_DL_ARENA_CLASSES") != nullptr;
    if (!enabled) return;
    // Scans run only every 300 swaps, for at most 32 periodic reports.
    // Failure reporting is separate so the terminal allocation is never hidden.
    if (!failure) {
        if (arena_class_reports_ >= 32 ||
            (arena_class_reports_ != 0 &&
             state_.swap_count - last_arena_class_report_swap_ < 300)) return;
        ++arena_class_reports_;
        last_arena_class_report_swap_ = state_.swap_count;
    }
    uint64_t retained_bytes = 0;
    for (const auto& block : retained_replay_blocks_) retained_bytes += block.second;
    if (retained_bytes != 0) {
        std::fprintf(stderr, "DL-ARENA retained_bound_blocks=%zu retained_bound_bytes=%llu\n",
                     retained_replay_blocks_.size(),
                     static_cast<unsigned long long>(retained_bytes));
    }
    constexpr std::array<const char*, 5> names{
        "indices", "uniforms", "descriptors", "registers", "other"};
    std::array<uint64_t, 5> host{}, resident_payload{};
    // Capacity bins: <=256 B, <=4 KiB, <=64 KiB, <=1 MiB, larger.
    std::array<uint64_t, 5> size_bins{}, age_bins{};
    uint64_t reserved = 0, aligned_payload = 0, raw_payload = 0;
    uint64_t free_bytes = 0, bound_reserved = 0;
    uint32_t largest_free = 0, details = 0;
    size_t resident = 0, bound_lists = 0;
    for (const auto& [address, list] : recorded_display_lists_) {
        // The failed list has already returned its old block, while its map
        // entry still contains the old reservation. Do not count it as live.
        const bool live = list.replay_capacity != 0 &&
                          !(failure && address == failed_list);
        uint64_t aligned = 0, raw = 0;
        for (const auto& command : list.commands) {
            if (command.data.empty()) continue;
            const auto& name = display_list_handler_names_[command.command - 1];
            const size_t kind = name == "GX2DrawIndexedEx" ? 0
                : (name == "GX2SetVertexUniformReg" ||
                   name == "GX2SetPixelUniformReg") ? 1
                : (name == "GX2SetPixelTexture" ||
                   name == "GX2SetColorBuffer" ||
                   name == "GX2SetColorBufferRegs") ? 2
                : name.ends_with("Reg") ? 3 : 4;
            host[kind] += command.data.size();
            if (live) resident_payload[kind] += command.data.size();
            aligned = ((aligned + 15) & ~uint64_t{15}) + command.data.size();
            raw += command.data.size();
        }
        aligned_payload += (aligned + 15) & ~uint64_t{15};
        raw_payload += raw;
        if (!live) continue;
        ++resident;
        reserved += list.replay_capacity;
        const uint32_t capacity = list.replay_capacity;
        ++size_bins[capacity <= 256 ? 0 : capacity <= 4096 ? 1
                    : capacity <= 65536 ? 2 : capacity <= 1048576 ? 3 : 4];
        const uint64_t age = state_.swap_count - list.last_used;
        // Age bins: current swap, 1..30, 31..120, 121..240, older.
        ++age_bins[age == 0 ? 0 : age <= 30 ? 1 : age <= 120 ? 2
                   : age <= 240 ? 3 : 4];
        const auto contains = [&](uint32_t pointer) {
            return pointer >= list.replay_address &&
                uint64_t{pointer} < uint64_t{list.replay_address} + capacity;
        };
        uint32_t textures = 0, colors = 0;
        for (const auto pointer : state_.pixel_texture_addresses)
            textures += contains(pointer);
        for (const auto& buffer : state_.color_buffers)
            colors += contains(buffer.args[0]);
        if (textures != 0 || colors != 0) {
            ++bound_lists;
            bound_reserved += capacity;
            if (failure && details++ < 16) {
                std::fprintf(stderr,
                    "DL-ARENA-BOUND swap=%llu list=%08X replay=%08X "
                    "capacity=%u payload=%u age=%llu textures=%u colors=%u\n",
                    static_cast<unsigned long long>(state_.swap_count), address,
                    list.replay_address, capacity, list.payload_size,
                    static_cast<unsigned long long>(age), textures, colors);
            }
        }
    }
    arena_for_each_free([&](uint32_t bytes, uint32_t) {
        free_bytes += bytes;
        largest_free = std::max(largest_free, bytes);
    });
    std::fprintf(stderr,
        "DL-ARENA-CLASSES swap=%llu failure=%u failed_list=%08X lists=%zu "
        "resident=%zu reserved=%llu host_payload=%llu host_aligned=%llu "
        "host_padding=%llu free=%llu largest_free=%u tail=%u "
        "bound_lists=%zu bound_reserved=%llu index_scratch_reserved=%u\n",
        static_cast<unsigned long long>(state_.swap_count), failure ? 1u : 0u,
        failed_list, recorded_display_lists_.size(), resident,
        static_cast<unsigned long long>(reserved),
        static_cast<unsigned long long>(raw_payload),
        static_cast<unsigned long long>(aligned_payload),
        static_cast<unsigned long long>(aligned_payload - raw_payload),
        static_cast<unsigned long long>(free_bytes), largest_free,
        kDisplayListReplayScratchSize - replay_data_cursor_, bound_lists,
        static_cast<unsigned long long>(bound_reserved),
        transient_indices_ ? 16u << 20 : 0u);
    for (size_t i = 0; i < names.size(); ++i) {
        std::fprintf(stderr,
            "DL-ARENA-CLASS name=%s host_bytes=%llu resident_payload_bytes=%llu\n",
            names[i], static_cast<unsigned long long>(host[i]),
            static_cast<unsigned long long>(resident_payload[i]));
    }
    for (size_t i = 0; i < size_bins.size(); ++i) {
        std::fprintf(stderr,
            "DL-ARENA-BIN bin=%zu size_lists=%llu age_lists=%llu\n", i,
            static_cast<unsigned long long>(size_bins[i]),
            static_cast<unsigned long long>(age_bins[i]));
    }
}

// zgfx3 NWIIU_SAMPLER_VALUE_LOG: draws whose sampler structs changed after the
// GX2SetPixelSampler call (with the gate these draws bind the call-time copy).
void Gx2Runtime::sampler_value_census(uint32_t pc) {
    for (uint32_t slot = 0; slot < kSamplerValueSlots; ++slot) {
        SamplerWords now{};
        bool readable = true;
        const auto read_words = [&](uint32_t at) {
            try {
                for (uint32_t k = 0; k < kSamplerValueWords; ++k)
                    now[k] = memory_.read32(at + 4 * k, pc);
            } catch (const GuestFault&) {
                readable = false;
            }
            return now;
        };
        if (!sampler_value_stale(sampler_value_, slot, read_words)) continue;
        const uint64_t n = ++sampler_value_.stale_draws;
        if (n > 16 && n % 4096 != 0) continue;
        const auto& w = sampler_value_.words[slot];
        std::fprintf(stderr,
                     "SAMPLER-VALUE stale swap=%llu draw=%llu slot=%u src=%08X set=%08X,%08X,%08X "
                     "now=%08X,%08X,%08X%s bound=%08X gate=%d n=%llu\n",
                     static_cast<unsigned long long>(state_.swap_count),
                     static_cast<unsigned long long>(state_.draw_count), slot,
                     sampler_value_.source[slot], w[0], w[1], w[2], now[0], now[1], now[2],
                     readable ? "" : " (unmapped)", state_.pixel_sampler_addresses[slot],
                     sampler_value_enabled() ? 1 : 0, static_cast<unsigned long long>(n));
    }
}

void Gx2Runtime::reserve_display_list_replay(uint32_t address, uint32_t pc,
                                            bool transient_indices) {
    auto& list = recorded_display_lists_.at(address);
    list.last_used = state_.swap_count;
    flush_replay_quarantine(false);  // csrender F5
    const uint32_t payload_size = transient_indices
        ? list.indexless_payload_size : list.payload_size;
    uint32_t replay_address = 0;
    uint32_t replay_capacity = 0;
    replay_address = list.replay_address;
    replay_capacity = list.replay_capacity;
    // Keep capacities aligned so released neighbors can coalesce.
    const uint32_t required =
        (static_cast<uint32_t>(payload_size) + 15) & ~uint32_t{15};
    const auto reuse_free_block = [&] {
        if (dl_arena_fast()) {
            uint32_t at = 0;
            if (!fast_free_.take(required, at)) return false;
            replay_address = at;
            replay_capacity = required;
            return true;
        }
        const auto best = replay_free_blocks_.lower_bound(required);
        if (best == replay_free_blocks_.end()) return false;
        replay_address = best->second;
        replay_capacity = required;
        // A merged free block may span many old lists. Reserving all
        // of it for one small list strands the remainder until that
        // list is retired and can exhaust the arena during gameplay.
        const uint32_t remainder = best->first - required;
        replay_free_blocks_.erase(best);
        if (remainder != 0) {
            replay_free_blocks_.emplace(remainder,
                                        replay_address + required);
        }
        return true;
    };
    if (required < replay_capacity) {
        // Guest list addresses are recycled across frames and scenes.
        // A smaller re-recording must not keep its old peak payload
        // reservation alive; no command in the new list uses this tail.
        release_replay_block(replay_address + required, replay_capacity - required);
        replay_capacity = required;
        if (required == 0) replay_address = 0;
    }
    if (required > replay_capacity) {
        // A list that outgrew its replay block gives the old block
        // back so re-recorded lists do not leak the bump arena.
        if (replay_capacity != 0) {
            release_replay_block(replay_address, replay_capacity);
            replay_address = 0;
            replay_capacity = 0;
        }
        bool reused = reuse_free_block();
        if (!reused) {
            replay_data_cursor_ =
                (replay_data_cursor_ + 15) & ~uint32_t{15};
            if (required >
                kDisplayListReplayScratchSize - replay_data_cursor_) {
                // Retire old host payloads as well as their optional replay
                // blocks. Deferred reservations may not fill the arena soon.
                {
                    ArenaTimer timer(g_arena_diag.quarantine_ns);
                    flush_replay_quarantine(true);  // csrender F5: arena pressure
                }
                last_display_list_gc_swap_ = 0;
                g_arena_diag.exhausted++;
                g_arena_diag.free_blocks = arena_free_count();
                g_arena_diag.lists = recorded_display_lists_.size();
                {
                    ArenaTimer timer(g_arena_diag.retire_ns);
                    retire_stale_display_lists();
                }
                const auto coalesce = [&] {
                ArenaTimer coalesce_timer(g_arena_diag.coalesce_ns);
                ++g_arena_diag.coalesces;
                // csrender F5: blocks released under pressure are quarantined;
                // the arena is about to fail, so wait for the render thread
                // and make them mergeable.
                flush_replay_quarantine(true);
                if (dl_arena_fast()) {
                    // always coalesced: only the bump cursor can still drop
                    replay_data_cursor_ =
                        fast_free_.trim_tail(kDisplayListReplayScratch +
                                             replay_data_cursor_) -
                        kDisplayListReplayScratch;
                    return;
                }
                std::vector<std::pair<uint32_t, uint32_t>> by_address;
                by_address.reserve(replay_free_blocks_.size());
                for (const auto& [capacity, address] : replay_free_blocks_) {
                    by_address.emplace_back(address, capacity);
                }
                std::sort(by_address.begin(), by_address.end());
                std::vector<std::pair<uint32_t, uint32_t>> merged;
                for (const auto& block : by_address) {
                    if (!merged.empty() &&
                        merged.back().first + merged.back().second ==
                            block.first) {
                        merged.back().second += block.second;
                    } else {
                        merged.push_back(block);
                    }
                }
                // A free block ending at the bump cursor lowers it.
                while (!merged.empty() &&
                       merged.back().first + merged.back().second ==
                           kDisplayListReplayScratch +
                               replay_data_cursor_) {
                    replay_data_cursor_ =
                        merged.back().first -
                        kDisplayListReplayScratch;
                    merged.pop_back();
                }
                replay_free_blocks_.clear();
                for (const auto& [address, capacity] : merged) {
                    replay_free_blocks_.emplace(capacity, address);
                }
                };
                coalesce();
                reused = reuse_free_block();
                if (!reused &&
                    required > kDisplayListReplayScratchSize - replay_data_cursor_ &&
                    [&] {
                        ArenaTimer timer(g_arena_diag.pressure_ns);
                        return release_display_list_blocks_under_pressure(address);
                    }() != 0) {
                    coalesce();
                    reused = reuse_free_block();
                }
            }
            if (!reused &&
                required >
                    kDisplayListReplayScratchSize -
                        replay_data_cursor_) {
                uint64_t live = 0, free = 0, payload = 0;
                uint32_t largest = 0, oldest_age = 0;
                uint32_t largest_payload = 0, largest_payload_command = 0;
                size_t payload_commands = 0;
                size_t resident = 0;
                for (const auto& cmd : list.commands) {
                    if (cmd.data.empty()) continue;
                    ++payload_commands;
                    if (cmd.data.size() > largest_payload) {
                        largest_payload = static_cast<uint32_t>(cmd.data.size());
                        largest_payload_command = cmd.command;
                    }
                }
                for (const auto& [list_address, list] : recorded_display_lists_) {
                    // The current list's old allocation was returned
                    // above; its map entry is replaced only on success.
                    if (list_address == address) continue;
                    live += list.replay_capacity;
                    if (list.replay_capacity != 0) {
                        ++resident;
                        oldest_age = std::max<uint32_t>(oldest_age,
                            state_.swap_count - list.last_used);
                    }
                    for (const auto& cmd : list.commands)
                        payload += cmd.data.size();
                }
                arena_for_each_free([&](uint32_t bytes, uint32_t) {
                    free += bytes; largest = std::max(largest, bytes);
                });
                std::fprintf(stderr,
                    "DL-ARENA accounting: list=%08X payload_commands=%zu "
                    "largest_payload=%u largest_command=%s live=%llu "
                    "payload=%llu free=%llu "
                    "largest_free=%u bump_remaining=%u resident=%zu "
                    "oldest_age=%u swap=%u\n",
                    address, payload_commands, largest_payload,
                    largest_payload_command == 0 ? "none" :
                        display_list_handler_names_[largest_payload_command - 1].c_str(),
                    static_cast<unsigned long long>(live),
                    static_cast<unsigned long long>(payload),
                    static_cast<unsigned long long>(free), largest,
                    kDisplayListReplayScratchSize - replay_data_cursor_, resident,
                    oldest_age, state_.swap_count);
                std::fprintf(stderr,
                             "DL-ARENA exhausted: required=%u lists=%zu "
                             "free_blocks=%zu\n",
                             required, recorded_display_lists_.size(),
                             arena_free_count());
                report_replay_arena(true, address);
                throw GuestFault(
                    "GX2 display list replay arena exhausted",
                    kDisplayListReplayScratch + replay_data_cursor_,
                    required, pc, MemoryAccess::write);
            }
            if (!reused) {
                replay_address =
                    kDisplayListReplayScratch + replay_data_cursor_;
                replay_capacity = required;
                replay_data_cursor_ += required;
            }
        }
    }
    list.replay_address = replay_address;
    list.replay_capacity = replay_capacity;
    report_replay_arena(false);
}

void Gx2Runtime::refresh_prepared_replay() {
    if (prepared_replay_swap_ == state_.swap_count) return;
    if (prepared_replay_trace_ && prepared_replay_swap_ != ~uint64_t{0} &&
        state_.swap_count % 100 == 0) {
        std::fprintf(stderr,
            "PREPARED-DL swap=%u enabled=%u typed=%llu generic=%llu\n",
            state_.swap_count, prepared_replay_ ? 1u : 0u,
            static_cast<unsigned long long>(prepared_replay_commands_),
            static_cast<unsigned long long>(generic_replay_commands_));
        prepared_replay_commands_ = generic_replay_commands_ = 0;
    }
    prepared_replay_swap_ = state_.swap_count;
    if (prepared_replay_control_.empty()) return;
    if (auto* file = std::fopen(prepared_replay_control_.c_str(), "r")) {
        char mode[16]{};
        const bool valid = std::fscanf(file, "%15s", mode) == 1;
        std::fclose(file);
        // Missing/incomplete controller writes keep the preceding mode.
        const std::string_view value = mode;
        if (!valid || (value != "baseline" && value != "prepared")) return;
        const bool next = value == "prepared";
        if (next != prepared_replay_) {
            std::fprintf(stderr, "PREPARED-DL-MODE swap=%u enabled=%u\n",
                         state_.swap_count, next ? 1u : 0u);
            prepared_replay_ = next;
        }
    }
}

void Gx2Runtime::apply_prepared_command(
    PreparedCommand kind, const RecordedDisplayListCommand& recorded,
    uint32_t data_address, uint32_t pc) {
    const auto& a = recorded.gpr;
    switch (kind) {
    case PreparedCommand::vertex_shader:
        bind_shader(memory_, a[0], 0x134, pc, state_.vertex_shader_address);
        break;
    case PreparedCommand::pixel_shader:
        bind_shader(memory_, a[0], 0xE8, pc, state_.pixel_shader_address);
        break;
    case PreparedCommand::fetch_shader:
        bind_shader(memory_, a[0], 0x20, pc, state_.fetch_shader_address);
        break;
    case PreparedCommand::vertex_uniforms:
    case PreparedCommand::pixel_uniforms: {
        const bool vertex = kind == PreparedCommand::vertex_uniforms;
        set_uniform_registers(memory_, a[0], a[1],
            recorded.data.empty() ? a[2] : data_address, pc,
            vertex ? state_.vertex_uniform_registers : state_.pixel_uniform_registers,
            vertex ? state_.vertex_uniforms_valid : state_.pixel_uniforms_valid);
        break;
    }
    case PreparedCommand::vertex_block:
    case PreparedCommand::pixel_block:
        bind_uniform_block(memory_, a[0], a[1], a[2], pc,
            kind == PreparedCommand::vertex_block ? state_.vertex_uniform_blocks
                                                  : state_.pixel_uniform_blocks);
        break;
    case PreparedCommand::vertex_texture:
        bind_texture(memory_, a[0], a[1], pc, state_.vertex_texture_addresses);
        break;
    case PreparedCommand::pixel_texture:
        bind_texture(memory_, recorded.data.empty() ? a[0] : data_address,
                     a[1], pc, state_.pixel_texture_addresses);
        break;
    case PreparedCommand::attrib_buffer:
        bind_attrib_buffer(memory_, a[0], a[1], a[2], a[3], pc,
                           state_.attribute_buffers);
        break;
    case PreparedCommand::generic:
        throw std::logic_error("generic GX2 command has no prepared operation");
    }
}

void Gx2Runtime::replay_display_list(uint32_t address, uint32_t size,
                                     uint32_t pc) {
    const auto found = recorded_display_lists_.find(address);
    if (found == recorded_display_lists_.end()) {
        return;
    }
    // hitch2 NWIIU_DL_SLOW: phase split of a slow replay (default off).
    static const double slow_ms = dlslow::parse_threshold_ms(
        NWII_CACHED_GETENV("NWIIU_DL_SLOW"));
    struct SlowDiag {
        bool on;
        std::chrono::steady_clock::time_point t0{};
        uint64_t cpu0{}, pre_ns{}, write_ns{};
        dlslow::TopN top;
        dlslow::Line line;
        const std::vector<std::string>* names;
        double threshold;
        static uint64_t cpu_ns() {
            timespec ts{};
            clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
            return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
        }
        static std::chrono::steady_clock::time_point now() {
            return std::chrono::steady_clock::now();
        }
        static uint64_t since(std::chrono::steady_clock::time_point a) {
            return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                now() - a).count());
        }
        ~SlowDiag() {
            if (!on) return;
            line.wall_ns = since(t0);
            line.cpu_ns = cpu_ns() - cpu0;
            line.pre_ns = pre_ns;
            line.write_ns = write_ns;
            if (line.wall_ns >= static_cast<uint64_t>(threshold * 1e6)) {
                std::string text = dlslow::format(line, top, *names);
                if (g_arena_diag.exhausted != 0) {
                    char extra[256];
                    std::snprintf(extra, sizeof extra,
                        " arena=exhausted:%u,free_blocks:%llu,lists:%llu,quarantine:%.3f,"
                        "retire:%.3f,coalesce:%.3f(x%u),pressure:%.3f",
                        g_arena_diag.exhausted,
                        static_cast<unsigned long long>(g_arena_diag.free_blocks),
                        static_cast<unsigned long long>(g_arena_diag.lists),
                        g_arena_diag.quarantine_ns / 1e6, g_arena_diag.retire_ns / 1e6,
                        g_arena_diag.coalesce_ns / 1e6, g_arena_diag.coalesces,
                        g_arena_diag.pressure_ns / 1e6);
                    text += extra;
                }
                std::fprintf(stderr, "%s\n", text.c_str());
            }
        }
    } slow{slow_ms >= 0.0, {}, 0, 0, 0, {}, {}, &display_list_handler_names_, slow_ms};
    if (slow.on) {
        g_arena_diag = ArenaDiag{};
        slow.t0 = SlowDiag::now();
        slow.cpu0 = SlowDiag::cpu_ns();
        slow.line.swap = state_.swap_count;
        slow.line.list = address;
    }
    refresh_prepared_replay();
    // Each active replay owns a disjoint scratch range. A nested call cannot
    // overwrite its caller's indices; capacity pressure uses the original path.
    constexpr uint32_t kIndexScratchBytes = 16u << 20;
    const uint32_t scratch_start = index_scratch_cursor_;
    const uint32_t scratch_size =
        (found->second.max_index_size + 15) & ~uint32_t{15};
    // csrender: the shared index scratch is rewritten by the next replay,
    // which a live-read render thread could still be reading.
    const bool transient_indices = transient_indices_ && !render_live_ &&
        (async_render_ || !event_dispatch_) && scratch_size != 0 &&
        scratch_size <= kIndexScratchBytes - index_scratch_cursor_;
    struct RestoreScratch {
        uint32_t& cursor;
        uint32_t saved;
        ~RestoreScratch() { cursor = saved; }
    } restore_scratch{index_scratch_cursor_, scratch_start};
    if (transient_indices) index_scratch_cursor_ += scratch_size;
    // Sync event dispatch waits until the renderer has consumed live memory;
    // async_record captures immutable bytes before returning. Nested replays
    // additionally keep their callers resident, even if they advance swaps.
    active_replay_lists_.push_back(address);
    struct ActiveReplay {
        std::vector<uint32_t>& lists;
        ~ActiveReplay() { lists.pop_back(); }
    } active_replay{active_replay_lists_};
    if (found->second.live_barrier != 0) {
        // csrender F4: re-recorded over its own replay block.
        if (render_live_)
            live_wait_(found->second.live_barrier, rthread::kFenceListRerecord);
        found->second.live_barrier = 0;
    }
    reserve_display_list_replay(address, pc, transient_indices);
    if (slow.on) slow.pre_ns = SlowDiag::since(slow.t0);
    found->second.last_used = state_.swap_count;
    ++stat_lists_replayed_;
    stat_replays_older_ += found->second.recorded_swap != state_.swap_count;
    const auto& display_list = found->second;
    // Opt-in, bounded wall-time attribution. Nested list calls contribute to
    // their parent's inclusive time but are subtracted from its self time.
    struct CommandTiming {
        uint64_t calls{}, inclusive_ns{}, self_ns{}, max_ns{};
    };
    struct ReplayProfile {
        std::vector<CommandTiming> commands;
        uint64_t completed_self_ns{};
        uint32_t depth{}, reports{};
        std::chrono::steady_clock::time_point last_report{};
    };
    static thread_local ReplayProfile timings;
    static const bool timing_enabled =
        NWII_CACHED_GETENV("NWIIU_DL_TIME_PROFILE") != nullptr;
    static const size_t profile_start = envparse::count_at_least(
        NWII_CACHED_GETENV("NWIIU_GRAPHICS_PROFILE_START_SWAP"), 0, 6000);
    const bool profile = timing_enabled && state_.swap_count >= profile_start &&
                         timings.reports < 64;
    struct ProfileDepth {
        ReplayProfile* value;
        explicit ProfileDepth(ReplayProfile* p) : value(p) {
            if (value != nullptr) ++value->depth;
        }
        ~ProfileDepth() { if (value != nullptr) --value->depth; }
    } profile_depth(profile ? &timings : nullptr);
    if (profile) timings.commands.resize(display_list_handlers_.size());
    flightrec::rec_verbose(flightrec::EvDlReplayBegin, address, size);
    struct ReplayEnd {
        uint32_t address;
        uint64_t commands;
        ~ReplayEnd() {
            flightrec::rec_verbose(flightrec::EvDlReplayEnd, address, commands);
        }
    } replay_end{address, display_list.commands.size()};
    uint32_t replay_data_offset = 0;
    const bool lean_replay = gx2lean::on(gx2lean::kReplay);
    const size_t scratch_depth = active_replay_lists_.size() - 1;
    if (lean_replay) {
        while (replay_scratch_.size() <= scratch_depth)
            replay_scratch_.push_back(std::make_unique<CPUContext>());
    }

    if (slow.on) slow.line.cmds = static_cast<uint32_t>(display_list.commands.size());
    uint32_t slow_index = 0;
    for (const auto& recorded : display_list.commands) {
        struct SlowCmd {
            SlowDiag& d; uint32_t index, command;
            std::chrono::steady_clock::time_point t0{};
            uint64_t cpu0{};
            SlowCmd(SlowDiag& diag, uint32_t i, uint32_t c) : d(diag), index(i), command(c) {
                if (d.on) t0 = SlowDiag::now();  // wall only: thread cpu time is a syscall
            }
            ~SlowCmd() {
                if (d.on) {
                    const uint64_t wall = SlowDiag::since(t0);
                    d.top.add({wall, 0, index, command});
                }
            }
        } slow_cmd{slow, slow_index++, recorded.command};
        const auto command_start = profile ? std::chrono::steady_clock::now()
            : std::chrono::steady_clock::time_point{};
        const uint64_t child_start = profile ? timings.completed_self_ns : 0;
        const uint32_t command = recorded.command;
        const uint32_t command_size = kDisplayListCommandTokenSize;
        if (size < display_list.size) {
            if (command_size > size) {
                throw GuestFault("GX2 display list ends within an HLE command",
                                 address, size, pc, MemoryAccess::read);
            }
            size -= command_size;
        }
        const uint32_t stack_words =
            display_list_stack_words_[command - 1];
        const auto slow_w0 = slow.on ? SlowDiag::now()
                                     : std::chrono::steady_clock::time_point{};
        if (stack_words != 0) {
            for (uint32_t index = 0; index < stack_words; ++index) {
                memory_.write32(kDisplayListReplayScratch + index * 4,
                                recorded.stack[index], pc);
            }
        }
        uint32_t data_address = 0;
        if (!recorded.data.empty()) {
            const bool scratch_index = transient_indices &&
                (lean_replay ? display_list_payload_arg_[command - 1] ==
                                   PayloadArg::indices_r6
                             : display_list_handler_names_[command - 1] ==
                                   "GX2DrawIndexedEx");
            replay_data_offset =
                (replay_data_offset + 15) & ~uint32_t{15};
            data_address =
                scratch_index ? kDisplayListReplayScratch + 0x1000 + scratch_start
                              : display_list.replay_address + replay_data_offset;
            if (!scratch_index && recorded.data.size() >
                display_list.replay_capacity - replay_data_offset) {
                throw GuestFault("GX2 display list payload is too large",
                                 data_address, recorded.data.size(), pc,
                                 MemoryAccess::write);
            }
            memory_.write_bytes(data_address, recorded.data, pc);
            if (!scratch_index)
                replay_data_offset += static_cast<uint32_t>(recorded.data.size());
        }
        if (slow.on) slow.write_ns += SlowDiag::since(slow_w0);
        try {
            const auto kind = display_list_prepared_commands_[command - 1];
            if (prepared_replay_ && !prepared_replay_diagnostics_ &&
                kind != PreparedCommand::generic) {
                apply_prepared_command(kind, recorded, data_address, pc);
                if (prepared_replay_trace_) ++prepared_replay_commands_;
            } else if (lean_replay) {
                // gx2lean replay: the handler sees the same registers as in
                // the fresh context below (pc, r1, r3-r10, f1-f8 lane 0, all
                // other gpr / lr / ctr / cr / xer zero, f1-f8 lane 1 zero);
                // nothing else of the scratch is reset because no GX2
                // handler reads it.
                CPUContext& replay = *replay_scratch_[scratch_depth];
                replay.gpr.fill(0);
                replay.pc = pc;
                replay.lr = 0;
                replay.ctr = 0;
                replay.xer = 0;
                replay.cr.fill(0);
                for (uint32_t index = 0; index < 8; ++index) {
                    replay.gpr[3 + index] = recorded.gpr[index];
                    replay.fpr[1 + index] = {recorded.fpr[index], 0};
                }
                if (stack_words != 0)
                    replay.gpr[1] = kDisplayListReplayScratch - stack_arg_offset_;
                if (!recorded.data.empty()) {
                    switch (display_list_payload_arg_[command - 1]) {
                    case PayloadArg::indices_r6: replay.gpr[6] = data_address; break;
                    case PayloadArg::uniforms_r5: replay.gpr[5] = data_address; break;
                    case PayloadArg::surface_pair_r3_r6:
                        replay.gpr[3] = data_address;
                        replay.gpr[6] = data_address + kCopySurfaceReplayStride;
                        break;
                    case PayloadArg::r3: replay.gpr[3] = data_address; break;
                    }
                }
                const auto action = display_list_handlers_[command - 1](replay, memory_);
                if (action != HleAction::return_to_lr) {
                    throw std::runtime_error(
                        "GX2 display list command requested control transfer");
                }
                if (prepared_replay_trace_) ++generic_replay_commands_;
            } else {
                CPUContext replay;
                replay.pc = pc;
                for (uint32_t index = 0; index < 8; ++index) {
                    replay.gpr[3 + index] = recorded.gpr[index];
                    replay.fpr[1 + index][0] = recorded.fpr[index];
                }
                if (stack_words != 0)
                    replay.gpr[1] = kDisplayListReplayScratch - stack_arg_offset_;
                if (!recorded.data.empty()) {
                    const auto& name = display_list_handler_names_[command - 1];
                    if (name == "GX2CopySurface") {
                        replay.gpr[3] = data_address;
                        replay.gpr[6] = data_address + kCopySurfaceReplayStride;
                    } else if (name == "GX2DrawIndexedEx") {
                        replay.gpr[6] = data_address;
                    }
                    else if (name == "GX2SetVertexUniformReg" ||
                             name == "GX2SetPixelUniformReg") {
                        replay.gpr[5] = data_address;
                    } else {
                        replay.gpr[3] = data_address;
                    }
                }
                const auto action = display_list_handlers_[command - 1](replay, memory_);
                if (action != HleAction::return_to_lr) {
                    throw std::runtime_error(
                        "GX2 display list command requested control transfer");
                }
                if (prepared_replay_trace_) ++generic_replay_commands_;
            }
        } catch (const GuestFault& fault) {
            throw GuestFault(
                "GX2 display list " +
                    display_list_handler_names_[command - 1] + ": " +
                    fault.what(),
                fault.address, fault.width, pc, fault.access);
        }
        if (profile) {
            const uint64_t elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - command_start).count();
            const uint64_t children = timings.completed_self_ns - child_start;
            const uint64_t self = elapsed > children ? elapsed - children : 0;
            auto& timing = timings.commands[command - 1];
            ++timing.calls;
            timing.inclusive_ns += elapsed;
            timing.self_ns += self;
            timing.max_ns = std::max(timing.max_ns, elapsed);
            timings.completed_self_ns += self;
        }
        if (size == 0) {
            break;
        }
    }
    if (profile && timings.depth == 1) {
        const auto now = std::chrono::steady_clock::now();
        if (timings.last_report == std::chrono::steady_clock::time_point{}) {
            timings.last_report = now;
        } else if (now - timings.last_report >= std::chrono::seconds(2)) {
            std::vector<std::pair<uint64_t, size_t>> hot;
            for (size_t i = 0; i < timings.commands.size(); ++i)
                if (timings.commands[i].calls != 0)
                    hot.emplace_back(timings.commands[i].self_ns, i);
            std::sort(hot.begin(), hot.end(), std::greater<>{});
            const double window_ms = std::chrono::duration<double, std::milli>(
                now - timings.last_report).count();
            for (size_t rank = 0; rank < std::min<size_t>(8, hot.size()); ++rank) {
                const auto index = hot[rank].second;
                const auto& t = timings.commands[index];
                std::fprintf(stderr,
                    "DL-TIME swap=%llu window_ms=%.1f name=%s calls=%llu "
                    "self_ms=%.3f inclusive_ms=%.3f max_ms=%.3f\n",
                    static_cast<unsigned long long>(state_.swap_count), window_ms,
                    display_list_handler_names_[index].c_str(),
                    static_cast<unsigned long long>(t.calls),
                    t.self_ns / 1e6, t.inclusive_ns / 1e6, t.max_ns / 1e6);
            }
            std::fill(timings.commands.begin(), timings.commands.end(), CommandTiming{});
            timings.last_report = now;
            ++timings.reports;
        }
    }
}

// Color Splash builds shader-binding display lists as raw PM4
// buffers, patches them with GX2PatchDisplayList, then GX2CopyDisplayList /
// GX2CallDisplayList's them. The HLE only knows recorded token lists, so a
// patched raw buffer used to be dropped and the shader never changed. Remember
// which shader each patched buffer binds and re-issue it as the equivalent
// GX2Set*Shader command when the buffer is copied or called.
static std::map<uint32_t, std::pair<uint32_t, uint32_t>> g_patched_shader_lists;

void Gx2Runtime::register_handlers(CafeRuntime& runtime) {
    // A later user-supplied override with the same symbol must remain generic.
    registering_builtin_handlers_ = true;
    struct RegistrationEnd {
        bool& active;
        ~RegistrationEnd() { active = false; }
    } registration_end{registering_builtin_handlers_};
    // minimal dmae / h264 stubs.
    runtime.register_handler(
        "dmae", "DMAECopyMem", [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t dst = cpu.gpr[3], src = cpu.gpr[4];
            const uint32_t count = cpu.gpr[5], endian = cpu.gpr[6];
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t v = memory_.read32(src + i * 4, cpu.pc);
                if (endian == 2) {
                    v = __builtin_bswap32(v);
                } else if (endian == 1) {
                    v = ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu);
                }
                memory_.write32(dst + i * 4, v, cpu.pc);
            }
            cpu.gpr[3] = 0;
            cpu.gpr[4] = 1;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "dmae", "DMAEFillMem", [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t dst = cpu.gpr[3], pattern = cpu.gpr[4];
            for (uint32_t i = 0; i < cpu.gpr[5]; ++i) {
                memory_.write32(dst + i * 4, pattern, cpu.pc);
            }
            cpu.gpr[3] = 0;
            cpu.gpr[4] = 1;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "dmae", "DMAEWaitDone", [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "dmae", "DMAEGetRetiredTimeStamp", [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 0;
            cpu.gpr[4] = 1;
            return HleAction::return_to_lr;
        });
    // Cemu h264_avc: MemoryRequirement sizes the work buffer, CheckMemSegmentation
    // accepts any range. Games do not tolerate MemoryRequirement failing.
    runtime.register_handler(
        "h264", "H264DECMemoryRequirement",
        [](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t profile = cpu.gpr[3], level = cpu.gpr[4];
            const uint32_t width = cpu.gpr[5], height = cpu.gpr[6];
            const uint32_t out = cpu.gpr[7];
            if (width < 32 || height < 32 || width > 2800 || height > 1408 ||
                out == 0 || level >= 52 ||
                (profile != 66 && profile != 77 && profile != 100)) {
                cpu.gpr[3] = 0x1010000;
                return HleAction::return_to_lr;
            }
            uint32_t size = 0;
            if (level < 0xB) size = 0x18Cu << 10;
            else if (level == 0xB) size = 0x384u << 10;
            else if (level <= 0x14) size = 0x948u << 10;
            else if (level == 0x15) size = 0x1290u << 10;
            else if (level <= 0x1E) size = 0x1FA4u << 10;
            else if (level == 0x1F) size = 0x4650u << 10;
            else if (level == 0x20) size = 0x1400000;
            else if (level <= 0x29) size = 0x8000u << 10;
            else if (level == 0x2A) size = 0x2200000;
            else if (level <= 0x32) size = 0x1AF40u << 10;
            else size = 0x2D000u << 10;
            memory.write32(out, size + 0x447, cpu.pc);
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "h264", "H264DECCheckMemSegmentation",
        [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    register_h264_decoder(runtime, machine_);
    runtime.register_handler(
        "gx2", "GX2DebugTagUserStringVA",
        [](CPUContext&, GuestMemory&) { return HleAction::return_to_lr; });
    runtime.register_handler(
        "gx2", "GX2DebugTagUserString",
        [](CPUContext&, GuestMemory&) { return HleAction::return_to_lr; });
    runtime.register_handler(
        "gx2", "GX2QueryBegin",
        [](CPUContext&, GuestMemory&) { return HleAction::return_to_lr; });
    runtime.register_handler(
        "gx2", "GX2QueryEnd",
        [](CPUContext&, GuestMemory&) { return HleAction::return_to_lr; });
    runtime.register_handler(
        "gx2", "GX2QueryGetOcclusionResult",
        [](CPUContext& cpu, GuestMemory& memory) {
            // The result is the second argument. Color Splash's Disco Ball
            // effect passes a stack uint64_t in r4 and leaves r5 unspecified.
            if (cpu.gpr[4] != 0) {
                memory.write64(cpu.gpr[4], 0, cpu.pc);
            }
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2Shutdown",
        [this](CPUContext&, GuestMemory&) {
            state_.initialized = false;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetPrimitiveRestartIndex",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.primitive_restart_index = cpu.gpr[3];
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetStreamOutEnable",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.stream_out_enable = {true, integer_arguments<8>(cpu, memory_)};
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetTessellation",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.tessellation = {true, integer_arguments<8>(cpu, memory_)};
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetMaxTessellationLevel",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.tessellation_limits.args[0] =
                float_arguments<1>(cpu)[0];
            state_.tessellation_limits.valid = true;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetMinTessellationLevel",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.tessellation_limits.args[1] =
                float_arguments<1>(cpu)[0];
            state_.tessellation_limits.valid = true;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetDepthOnlyControl",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.depth_only_control =
                {true, integer_arguments<8>(cpu, memory_)};
            if (state_regs_on()) {  // pmfix F4: the renderer reads depth_stencil
                state_.depth_stencil = {true, depth_only_to_depth_stencil(
                                                  cpu.gpr[3], cpu.gpr[4],
                                                  cpu.gpr[5])};
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetCullOnlyControl",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.cull_only_control =
                {true, integer_arguments<8>(cpu, memory_)};
            if (state_regs_on()) {  // pmfix F4: the renderer reads polygon_control
                state_.polygon_control = {true, cull_only_to_polygon_control(
                                                    cpu.gpr[3], cpu.gpr[4],
                                                    cpu.gpr[5])};
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetPolygonOffset",
        [this](CPUContext& cpu, GuestMemory&) {
            // wwhd4: all five (frontOffset, frontScale, backOffset, backScale,
            // clamp) as float bits; NWIIU_POLY_OFFSET reads them.
            const auto values = float_arguments<5>(cpu);
            std::copy(values.begin(), values.end(),
                      state_.polygon_offset.args.begin());
            state_.polygon_offset.valid = true;
            if (polyofs_log_on()) {  // pm-silhouette: does the game use polygon offset?
                const auto f5 = float_arguments<5>(cpu);
                std::vector<double> v;
                for (const auto bits : f5) v.push_back(std::bit_cast<float>(static_cast<uint32_t>(bits)));
                polyofs_log("GX2SetPolygonOffset", v);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetPointLimits",
        [this](CPUContext& cpu, GuestMemory&) {
            const auto values = float_arguments<2>(cpu);
            std::copy(values.begin(), values.end(),
                      state_.point_limits.args.begin());
            state_.point_limits.valid = true;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetStencilMaskReg",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.stencil_mask_reg =
                {true, integer_arguments<8>(cpu, memory_)};
            if (state_regs_on() && cpu.gpr[3] != 0) {  // pmfix F4
                state_.stencil_mask = {true, decode_stencil_mask_reg(
                                                 memory_.read32(cpu.gpr[3], cpu.pc),
                                                 memory_.read32(cpu.gpr[3] + 4, cpu.pc))};
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetStreamOutBuffer",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.stream_out_buffer =
                {true, integer_arguments<8>(cpu, memory_)};
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetStreamOutContext",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.stream_out_context =
                {true, integer_arguments<8>(cpu, memory_)};
            return HleAction::return_to_lr;
        });
    // Cemu GX2_Streamout.cpp GX2SaveStreamOutContext emits a
    // STRMOUT_BUFFER_UPDATE packet that stores the write offset into the
    // buffer's context; stream-out is state-only in this renderer (nothing
    // writes through it), so the call is recorded like GX2SetStreamOutContext.
    runtime.register_handler(
        "gx2", "GX2SaveStreamOutContext",
        [this](CPUContext& cpu, GuestMemory&) {
            if (cpu.gpr[3] < 4) {  // GX2_MAX_STREAMOUT_BUFFERS
                state_.stream_out_save =
                    {true, integer_arguments<8>(cpu, memory_)};
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetDRCGamma",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.drc_gamma = {true, {cpu.gpr[3], cpu.gpr[4]}};
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetComputeShader",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.compute_shader_address = cpu.gpr[3];
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SurfaceIsCompressed",
        [](CPUContext& cpu, GuestMemory&) {
            const uint32_t format = cpu.gpr[3] & 0xFF;
            cpu.gpr[3] = format >= 0x31 && format <= 0x35;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2GetSurfaceFormatBits",
        [](CPUContext& cpu, GuestMemory&) {
            const auto bits = gx2_surface_format_bits(cpu.gpr[3]);
            cpu.gpr[3] = bits.value_or(0);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2GetSurfaceSwizzle",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t surface = cpu.gpr[3];
            memory.validate_range(surface + 0x34, 4, cpu.pc,
                                  MemoryAccess::read);
            cpu.gpr[3] = memory.read32(surface + 0x34, cpu.pc);
            return HleAction::return_to_lr;
        });
    // AGL retires command-ring sections once the sampled GPU cycle,
    // converted through GX2GPUTimeToCPUTime (identity here), is in the
    // past. Report the current tick so sampled points always appear
    // consumed; UINT64_MAX would park every ring section forever.
    const auto sample_gpu_cycle = [this](CPUContext& cpu,
                                         GuestMemory& memory) {
        const uint64_t cycle =
            machine_ == nullptr ? 1 : machine_->current_time_ticks();
        memory.write64(cpu.gpr[3], cycle, cpu.pc);
        return HleAction::return_to_lr;
    };
    runtime.register_handler("gx2", "GX2SampleTopGPUCycle",
                             sample_gpu_cycle);
    runtime.register_handler("gx2", "GX2SampleBottomGPUCycle",
                             sample_gpu_cycle);
    runtime.register_handler(
        "gx2", "GX2GPUTimeToCPUTime",
        [](CPUContext&, GuestMemory&) { return HleAction::return_to_lr; });
runtime.register_handler(
    "gx2", "GX2GetSystemTVScanMode",
    [](CPUContext& cpu, GuestMemory&) {
        // 3 = GX2_TV_SCAN_MODE_480P (the long-standing answer); wwhd3
        // NWIIU_TV_SCAN_MODE overrides it (1080p = what Cemu reports).
        static const uint32_t mode =
            tv_scan_mode_from(NWII_CACHED_GETENV("NWIIU_TV_SCAN_MODE"));
        cpu.gpr[3] = mode;
        return HleAction::return_to_lr;
    });
runtime.register_handler(
    "gx2", "GX2GetSystemTVAspectRatio",
    [](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = 1; // GX2_ASPECT_RATIO_16_9
        return HleAction::return_to_lr;
    });
    runtime.register_handler(
        "gx2", "GX2Flush", [this](CPUContext&, GuestMemory&) {
            ++state_.flush_count;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2DrawDone", [this](CPUContext& cpu, GuestMemory&) {
            // csrender F1 (Cemu GX2DrawDone: wait for the last submitted
            // timestamp to retire): everything queued is executed on return.
            live_frame_fence(rthread::kFenceDrawDone, false);
            ++state_.flush_count;
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2WaitForVsync", [this](CPUContext& cpu, GuestMemory&) {
            SwapPacer* const pacer = resolve_pacer();
            // NWIIU_PACE_VSYNC_SLEEP=1 (paced + clock tie): block the guest
            // thread until the next vblank like the hardware, instead of
            // sleeping the host thread and then only yielding. A yield never
            // lets lower-priority threads of that core run, so a title whose
            // render loop waits for vsync starved its loader threads and hung
            // at boot (Color Splash on b2: 2 draws/swap forever). The host
            // wait now happens in the idle path (GuestClockTie::idle_to) when
            // nothing else is runnable; GX2SwapScanBuffers still paces flips.
            if (pacer != nullptr && clock_tie_ != nullptr && pace_vsync_sleep() &&
                machine_ != nullptr) {
                machine_->clamp_clock_to_wall();
                ++state_.vsync_wait_count;
                state_.last_vsync =
                    std::max<uint64_t>(1, machine_->current_time_ticks());
                machine_->sleep_current(
                    std::max<uint64_t>(1, clock_tie_->ticks_for_ns(pacer->ns_to_next_vblank())));
                cpu.pc = cpu.lr;
                return HleAction::reschedule;
            }
            if (pacer != nullptr) {
                const auto t_sleep = std::chrono::steady_clock::now();
                pacer->wait_vsync();
                pace_sleep_ns_ += std::chrono::duration_cast<
                                      std::chrono::nanoseconds>(
                                      std::chrono::steady_clock::now() -
                                      t_sleep).count();
                if (machine_ != nullptr) {
                    machine_->clamp_clock_to_wall();
                }
            }
            ++state_.vsync_wait_count;
            state_.last_vsync =
                machine_ == nullptr
                    ? state_.vsync_wait_count
                    : std::max<uint64_t>(1, machine_->current_time_ticks());
            if (machine_ == nullptr) {
                return HleAction::return_to_lr;
            }
            // Paced: the host vblank wait above was the sleep and guest time
            // follows wall, so just yield (no extra virtual 1/60 s).
            if (pacer == nullptr || clock_tie_ == nullptr) {
                machine_->sleep_current(abi::kBusClockSpeed / 60);
            }
            cpu.pc = cpu.lr;
            return HleAction::reschedule;
        });
    runtime.register_handler(
        "gx2", "GX2SwapScanBuffers", [this](CPUContext&, GuestMemory&) {
            // csrender F2: the frame's draws are finished before the flip
            // is paced, so no draw of this frame is in flight when the guest
            // starts the next one and the present stays on the vblank grid.
            live_frame_fence(rthread::kFenceSwap, true);
            // Pace first: the flip happens on the vblank, so the present
            // (notify below) is evenly spaced.
            // NWIIU_PACE_VSYNC_SLEEP=1 (paced + clock tie): a swap that must
            // wait for the previous flip blocks only this guest thread and
            // re-executes once the wait is over. Sleeping the host here froze
            // every guest core for most of each frame with one host thread,
            // so Color Splash's loader threads never got to run (stall after
            // data_btl_map, 2-3 draws/swap). Residual waits < 1 ms still
            // sleep the host (bounded, keeps the present on the grid).
            if (SwapPacer* pacer = resolve_pacer();
                pacer != nullptr && clock_tie_ != nullptr &&
                machine_ != nullptr && pace_vsync_sleep()) {
                constexpr int64_t kGuestBlockMinNs = 1000000;
                const int64_t wait = pacer->swap_wait_ns(state_.swap_interval);
                if (wait > kGuestBlockMinNs) {
                    machine_->clamp_clock_to_wall();
                    ++pace_swap_blocks_;
                    machine_->sleep_current(
                        std::max<uint64_t>(1, clock_tie_->ticks_for_ns(wait)));
                    return HleAction::reschedule;  // pc stays: swap re-executes
                }
            }
            if (SwapPacer* pacer = resolve_pacer()) {
                const auto t_sleep = std::chrono::steady_clock::now();
                pacer->swap(state_.swap_interval);
                pace_sleep_ns_ += std::chrono::duration_cast<
                                      std::chrono::nanoseconds>(
                                      std::chrono::steady_clock::now() -
                                      t_sleep).count();
                if (machine_ != nullptr) {
                    machine_->clamp_clock_to_wall();
                }
            }
            // Stats also run unpaced (NWIIU_SWAP_PACE=0) as the control.
            pace_stats(static_cast<uint64_t>(state_.swap_count) + 1);
            ++state_.swap_count;
            ++state_.flip_count;
            // NWIIU_DRAW_STATS=1: per-100-swap draw / display-list summary.
            if (state_.swap_count % 100 == 0 &&
                NWII_CACHED_GETENV("NWIIU_DRAW_STATS") != nullptr) {
                std::fprintf(
                    stderr,
                    "DRAW-STATS swap=%llu draws=%llu (+%llu) dl_calls=+%llu "
                    "lists_recorded=+%llu lists_replayed=+%llu "
                    "replays_of_older_recording=+%llu\n",
                    static_cast<unsigned long long>(state_.swap_count),
                    static_cast<unsigned long long>(state_.draw_count),
                    static_cast<unsigned long long>(state_.draw_count -
                                                    stat_last_draws_),
                    static_cast<unsigned long long>(stat_display_list_calls_),
                    static_cast<unsigned long long>(stat_lists_recorded_),
                    static_cast<unsigned long long>(stat_lists_replayed_),
                    static_cast<unsigned long long>(stat_replays_older_));
                stat_lists_recorded_ = stat_lists_replayed_ = stat_replays_older_ = 0;
                stat_last_draws_ = state_.draw_count;
                stat_display_list_calls_ = 0;
            }
            state_.last_flip =
                machine_ == nullptr
                    ? state_.swap_count
                    : std::max<uint64_t>(1, machine_->current_time_ticks());
            notify(Gx2Event::swap_scan_buffers);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2GetSwapStatus",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const std::array<uint32_t, 4> outputs{
                cpu.gpr[3], cpu.gpr[4], cpu.gpr[5], cpu.gpr[6]};
            for (size_t index = 0; index < outputs.size(); ++index) {
                if (outputs[index] != 0) {
                    memory.validate_range(outputs[index], index < 2 ? 4 : 8,
                                          cpu.pc, MemoryAccess::write);
                }
            }
            if (outputs[0] != 0) {
                memory.write32(outputs[0], state_.swap_count, cpu.pc);
            }
            if (outputs[1] != 0) {
                memory.write32(outputs[1], state_.flip_count, cpu.pc);
            }
            if (outputs[2] != 0) {
                memory.write64(outputs[2], state_.last_flip, cpu.pc);
            }
            if (outputs[3] != 0) {
                memory.write64(outputs[3], state_.last_vsync, cpu.pc);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetContextState",
        [this](CPUContext& cpu, GuestMemory& memory) {
            if (cpu.gpr[3] != 0) {
                memory.validate_range(cpu.gpr[3], 0xA100, cpu.pc,
                                      MemoryAccess::read);
            }
            state_.context_state_address = cpu.gpr[3];
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2Init", [this](CPUContext& cpu, GuestMemory&) {
            auto pending = parse_init(memory_, cpu.gpr[3], cpu.pc);
            state_ = pending;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2PatchDisplayList",
        [this](CPUContext& cpu, GuestMemory& memory) {
            const uint32_t display_list = cpu.gpr[3];
            const uint32_t patch_type = cpu.gpr[4];
            const uint32_t patch_offset = cpu.gpr[5];
            const uint32_t shader = cpu.gpr[6];
            if (NWII_CACHED_GETENV("NWIIU_DL_NAMES") != nullptr) {
                const auto rec = recorded_display_lists_.find(display_list);
                std::fprintf(stderr,
                             "PATCHDL dl=%08X type=%u off=%u shader=%08X rec=%d ncmd=%zu lr=%08X",
                             display_list, patch_type, patch_offset, shader,
                             rec != recorded_display_lists_.end(),
                             rec == recorded_display_lists_.end() ? size_t{0} : rec->second.commands.size(),
                             cpu.lr);
                if (rec != recorded_display_lists_.end()) {
                    const size_t idx = patch_offset / 4;
                    if (idx < rec->second.commands.size()) {
                        std::fprintf(stderr, " cmd[off/4]=%s",
                            display_list_handler_names_[rec->second.commands[idx].command - 1].c_str());
                    }
                }
                std::fputc('\n', stderr);
            }
            if ((patch_offset & 3u) != 0) {
                throw GuestFault("unaligned GX2 display-list patch offset",
                                 patch_offset, 4, cpu.pc,
                                 MemoryAccess::write);
            }

            uint32_t program_address_offset = 0;
            uint32_t shader_size = 0;
            switch (patch_type) {
            case 1:  // GX2_FETCH_SHADER
                program_address_offset = 0x0C;
                shader_size = 0x20;
                break;
            case 2:  // GX2_VERTEX_SHADER
                program_address_offset = 0xD4;
                shader_size = 0x134;
                break;
            case 3:  // GX2_GEOMETRY_COPY_SHADER
                program_address_offset = 0x58;
                shader_size = 0xB0;
                break;
            case 4:  // GX2_GEOMETRY_SHADER
                program_address_offset = 0x50;
                shader_size = 0xB0;
                break;
            case 5:  // GX2_PIXEL_SHADER
                program_address_offset = 0xA8;
                shader_size = 0xE8;
                break;
            default:
                throw GuestFault("unsupported GX2 display-list patch type",
                                 patch_type, 4, cpu.pc,
                                 MemoryAccess::read);
            }

            const uint64_t patch_address =
                static_cast<uint64_t>(display_list) + patch_offset + 8u;
            if (patch_address + 4u > (uint64_t{1} << 32)) {
                throw GuestFault("GX2 display-list patch address overflow",
                                 display_list, patch_offset + 12u, cpu.pc,
                                 MemoryAccess::write);
            }
            memory.validate_range(shader, shader_size, cpu.pc,
                                  MemoryAccess::read);
            g_patched_shader_lists[display_list] = {patch_type, shader};
            const uint32_t target = static_cast<uint32_t>(patch_address);
            memory.validate_range(target, 4, cpu.pc, MemoryAccess::write);
            const uint32_t program =
                memory.read32(shader + program_address_offset, cpu.pc);
            if (NWII_CACHED_GETENV("NWIIU_DL_NAMES") != nullptr) {
                std::fprintf(stderr, "PATCHDL-DUMP type=%u prog=%08X obj:", patch_type, program);
                for (uint32_t o = 0; o < shader_size; o += 4) {
                    std::fprintf(stderr, " %X:%08X", o, memory.read32(shader + o, cpu.pc));
                }
                std::fprintf(stderr, "\n  dl before:");
                for (uint32_t o = 0; o < 0x30; o += 4) {
                    std::fprintf(stderr, " %08X", memory.read32(display_list + o, cpu.pc));
                }
                std::fputc('\n', stderr);
            }
            memory.write32(target, program >> 8, cpu.pc);
            return HleAction::return_to_lr;
        });
    // raw PM4 shader-binding display lists. The game keeps tiny fake
    // GX2 shader objects (only the program pointer is valid) and the real
    // shader state lives in the PM4 buffer itself (SET_CONTEXT_REG packets,
    // patched with the program address >> 8 by GX2PatchDisplayList). Decode the
    // buffer like Latte does, synthesise real GX2VertexShader / PixelShader /
    // FetchShader objects from the register values in a private guest region and
    // bind them with the equivalent GX2Set*Shader command.
    const auto apply_patched_shader_list = [this](CPUContext& cpu) {
        static const bool enabled =
            NWII_CACHED_GETENV("NWIIU_DL_PATCH_SHADERS") != nullptr;
        if (!enabled) {
            // pmload: the game binds PM4 display-list shaders but the gate is
            // off: its UI draws will run bogus shaders. Count it (load overlay)
            // and say so once.
            static bool hinted = false;
            loadscreen::unpatched_binds().fetch_add(1, std::memory_order_relaxed);
            if (!hinted) {
                hinted = true;
                std::fprintf(stderr,
                             "NWIIU: the game binds display-list shaders but "
                             "NWIIU_DL_PATCH_SHADERS is not set: the UI will render as "
                             "garbage. Set NWIIU_PROFILE=color-splash (or see "
                             "configs/color-splash.toml).\n");
            }
            return false;
        }
        static const bool trace = NWII_CACHED_GETENV("NWIIU_DL_NAMES") != nullptr;
        const bool lean_copydl = gx2lean::on(gx2lean::kCopyDl);
        // gx2lean copydl: start the handler search at the first handler of
        // that name (the loops below take the first match), or past the end.
        const auto lean_first_index = [this](std::string_view wanted) -> size_t {
            const uint32_t found = display_list_index(wanted);
            return found != 0 ? found - 1 : display_list_handler_names_.size();
        };
        const uint32_t list = cpu.gpr[3];
        const uint32_t bytes = cpu.gpr[4] & ~3u;
        std::vector<uint32_t> list_words(bytes / 4);
        if (lean_copydl) {
            // gx2lean copydl: one bounds-checked read of the whole list
            // (the handlers validated the range already) instead of a
            // checked read32 per word; same host-endian words.
            std::vector<uint8_t> raw(list_words.size() * 4);
            memory_.read_bytes(list, raw, cpu.pc);
            for (size_t i = 0; i < list_words.size(); ++i) {
                uint32_t w;
                std::memcpy(&w, raw.data() + i * 4, 4);
                list_words[i] = __builtin_bswap32(w);
            }
        } else {
            for (uint32_t i = 0; i < list_words.size(); ++i) {
                list_words[i] = memory_.read32(list + i * 4, cpu.pc);
            }
        }
        // Shared pure decode (also used by the offline shader scanner).
        // gx2lean copydl: decode_list is pure, so equal words reuse the
        // previous decode (exact word compare, not just the hash).
        std::shared_ptr<const pm4::DecodedList> decoded_ptr;
        if (lean_copydl) {
            static std::unordered_map<
                uint64_t, std::vector<std::pair<std::vector<uint32_t>,
                                                std::shared_ptr<const pm4::DecodedList>>>>
                decode_cache;
            static size_t decode_cache_entries = 0;
            uint64_t key = 0xCBF29CE484222325ull ^ list_words.size();
            for (const uint32_t w : list_words) key = (key ^ w) * 0x100000001B3ull;
            auto& bucket = decode_cache[key];
            for (const auto& [words, value] : bucket) {
                if (words == list_words) {
                    decoded_ptr = value;
                    break;
                }
            }
            if (decoded_ptr == nullptr) {
                if (decode_cache_entries >= 4096) {
                    decode_cache.clear();
                    decode_cache_entries = 0;
                }
                decoded_ptr = std::make_shared<const pm4::DecodedList>(
                    pm4::decode_list(list_words));
                decode_cache[key].emplace_back(list_words, decoded_ptr);
                ++decode_cache_entries;
            }
        } else {
            decoded_ptr = std::make_shared<const pm4::DecodedList>(
                pm4::decode_list(list_words));
        }
        const pm4::DecodedList& decoded = *decoded_ptr;
        const auto& ctx = decoded.ctx;
        const auto& uniform_blocks = decoded.uniform_blocks;
        const bool bad = decoded.bad;
        if (trace) {
            for (const auto& block : uniform_blocks) {
                std::fprintf(stderr,
                             "PM4-UBLOCK list=%08X %s index=%u "
                             "address=%08X size=%u\n",
                             list, block.pixel ? "PS" : "VS", block.index,
                             block.address, block.size);
            }
        }
        bool issued_blocks = false;
        for (const auto& block : uniform_blocks) {
            // Same effect as the guest calling GX2Set{Pixel,Vertex}UniformBlock
            // (recorded when a display list is being built).
            const char* wanted = block.pixel ? "GX2SetPixelUniformBlock"
                                             : "GX2SetVertexUniformBlock";
            if (block.size == 0 || block.index >= 16) {
                continue;
            }
            try {
                memory_.validate_range(block.address, block.size, cpu.pc,
                                       MemoryAccess::read);
            } catch (const GuestFault&) {
                continue;
            }
            for (size_t index = lean_copydl ? lean_first_index(wanted) : 0;
                 index < display_list_handler_names_.size(); ++index) {
                if (display_list_handler_names_[index] != wanted) {
                    continue;
                }
                CPUContext issue = cpu;
                issue.gpr[3] = block.index;
                issue.gpr[4] = block.size;
                issue.gpr[5] = block.address;
                if (!record_display_list_command(
                        static_cast<uint32_t>(index + 1), issue)) {
                    display_list_handlers_[index](issue, memory_);
                }
                issued_blocks = true;
                break;
            }
        }
        if (ctx.empty()) {
            return issued_blocks;
        }
        if (NWII_CACHED_GETENV("NWIIU_VISUAL_TRACE") != nullptr) {
            // pmvisual: which state registers raw display lists carry
            // (SX_ALPHA_TEST_CONTROL 0x104, SX_ALPHA_REF 0x10E, DB_DEPTH_CONTROL
            // 0x200, PA_SU_SC_MODE_CNTL 0x205, blend 0x1E0, colour ctl 0x202).
            static std::set<std::array<uint32_t, 8>> seen;
            const std::array<uint32_t, 8> key{
                decoded.has(0x104) ? decoded.reg(0x104) : 0xFFFFFFFFu,
                decoded.has(0x10E) ? decoded.reg(0x10E) : 0xFFFFFFFFu,
                decoded.has(0x200) ? decoded.reg(0x200) : 0xFFFFFFFFu,
                decoded.has(0x205) ? decoded.reg(0x205) : 0xFFFFFFFFu,
                decoded.has(0x1E0) ? decoded.reg(0x1E0) : 0xFFFFFFFFu,
                decoded.has(0x202) ? decoded.reg(0x202) : 0xFFFFFFFFu,
                decoded.has(0x08E) ? decoded.reg(0x08E) : 0xFFFFFFFFu,
                decoded.has(0x210) ? 1u : 0u};
            if (seen.size() < 400 && seen.insert(key).second) {
                std::fprintf(stderr,
                             "PM4-STATE alpha_ctl=%08X alpha_ref=%08X "
                             "depth=%08X su=%08X blend0=%08X cc=%08X tm=%08X ps=%u\n",
                             key[0], key[1], key[2], key[3], key[4], key[5],
                             key[6], key[7]);
            }
        }
        {
            // blend / color-control / target-mask registers.
            const pm4::BlendRegs blend = pm4::blend_regs(decoded);
            const uint32_t valid = blend.valid;
            if (valid != 0) {
                for (size_t index = lean_copydl ? lean_first_index("NWIIU_SetLatteBlendRegs") : 0;
                     index < display_list_handler_names_.size(); ++index) {
                    if (display_list_handler_names_[index] != "NWIIU_SetLatteBlendRegs") {
                        continue;
                    }
                    CPUContext issue = cpu;
                    issue.gpr[3] = blend.color_control;
                    issue.gpr[4] = blend.blend_control;
                    issue.gpr[5] = blend.target_mask;
                    issue.gpr[6] = valid;
                    if (!record_display_list_command(
                            static_cast<uint32_t>(index + 1), issue)) {
                        display_list_handlers_[index](issue, memory_);
                    }
                    break;
                }
            }
        }
        for (uint32_t target = 1; target < 8; ++target) {
            if (!decoded.has(0x1E0 + target)) {
                continue;
            }
            for (size_t index = lean_copydl ? lean_first_index("NWIIU_SetLatteBlendTarget") : 0;
                 index < display_list_handler_names_.size(); ++index) {
                if (display_list_handler_names_[index] != "NWIIU_SetLatteBlendTarget") {
                    continue;
                }
                CPUContext issue = cpu;
                issue.gpr[3] = target;
                issue.gpr[4] = decoded.reg(0x1E0 + target);
                if (!record_display_list_command(
                        static_cast<uint32_t>(index + 1), issue)) {
                    display_list_handlers_[index](issue, memory_);
                }
                break;
            }
        }
        if (NWII_CACHED_GETENV("NWIIU_ALPHA_TEST") != nullptr &&
            (decoded.has(0x104) || decoded.has(0x10E))) {
            for (size_t index = lean_copydl ? lean_first_index("NWIIU_SetLatteAlphaTest") : 0;
                 index < display_list_handler_names_.size(); ++index) {
                if (display_list_handler_names_[index] != "NWIIU_SetLatteAlphaTest") {
                    continue;
                }
                CPUContext issue = cpu;
                issue.gpr[3] = decoded.reg(0x104);
                issue.gpr[4] = decoded.reg(0x10E);
                issue.gpr[5] = (decoded.has(0x104) ? 1u : 0u) |
                               (decoded.has(0x10E) ? 2u : 0u);
                if (!record_display_list_command(
                        static_cast<uint32_t>(index + 1), issue)) {
                    display_list_handlers_[index](issue, memory_);
                }
                break;
            }
        }
        // Private guest region for the synthesised objects.
        constexpr uint32_t kBase = 0x60000000, kSize = 0x1000000;
        static uint32_t next = 0;
        static std::map<uint64_t, uint32_t> cache;
        // pmspeed2 NWIIU_SYNTH_FAST=1: front cache keyed by a word-wise hash of
        // the words + raw program bytes (before the extent scan), so a repeated
        // shader skips the byte-wise FNV and latte_program_extent.
        static const bool synth_fast =
            NWII_CACHED_GETENV("NWIIU_SYNTH_FAST") != nullptr;
        static std::unordered_map<uint64_t, uint32_t> fast_cache;
        try {
            memory_.validate_range(kBase, kSize, 0, MemoryAccess::write);
        } catch (const GuestFault&) {
            memory_.map(kBase, kSize, {true, true, false});
        }
        // The game rewrites its dynamic shader program buffers after the draw
        // is queued, so snapshot the program bytes into the private region
        // (words[size_word] = size bytes, words[ptr_word] = program address).
        // Bumped whenever the private region wraps and the caches above are
        // cleared (gx2lean copydl entries from before are then stale).
        static uint64_t synth_generation = 0;
        const auto synth_inner = [&](std::vector<uint32_t> words, uint32_t size_word,
                                     uint32_t ptr_word) {
            const uint32_t prog = words[ptr_word];
            uint32_t size = std::min<uint32_t>(words[size_word], pm4::kMaxProgramBytes);
            std::vector<uint8_t> code(size);
            uint64_t fast_key = 0;
            if (size != 0) {
                memory_.read_bytes(prog, code, cpu.pc);
                if (synth_fast) {
                    fast_key = 0x9E3779B97F4A7C15ull ^ size;
                    for (uint32_t i = 0; i < words.size(); ++i) {
                        if (i != ptr_word) {
                            fast_key = (fast_key ^ words[i]) * 0x100000001B3ull;
                            fast_key ^= fast_key >> 29;
                        }
                    }
                    const uint8_t* cp = code.data();
                    size_t n = code.size();
                    for (; n >= 8; n -= 8, cp += 8) {
                        uint64_t w;
                        std::memcpy(&w, cp, 8);
                        fast_key = (fast_key ^ w) * 0x9FB21C651E98DF25ull;
                        fast_key ^= fast_key >> 32;
                    }
                    uint64_t tail = 0;
                    std::memcpy(&tail, cp, n);
                    fast_key = (fast_key ^ tail) * 0x9FB21C651E98DF25ull;
                    fast_key ^= fast_key >> 32;
                    if (const auto hit = fast_cache.find(fast_key);
                        hit != fast_cache.end()) {
                        return hit->second;
                    }
                }
                // SQ_PGM_SIZE can omit trailing fetch clauses (NW4F shaders):
                // extend to what the control flow references.
                const uint32_t extent = static_cast<uint32_t>(
                    std::min<size_t>(latte_program_extent(code), pm4::kMaxProgramBytes));
                if (extent > size) {
                    size = extent;
                    code.assign(size, 0);
                    memory_.read_bytes(prog, code, cpu.pc);
                    words[size_word] = size;
                }
            }
            uint64_t h = 1469598103934665603ull;
            for (uint32_t i = 0; i < words.size(); ++i) {
                if (i != ptr_word) h = (h ^ words[i]) * 1099511628211ull;
            }
            for (const uint8_t v : code) {
                h = (h ^ v) * 1099511628211ull;
            }
            const auto f = cache.find(h);
            if (f != cache.end()) {
                if (synth_fast && fast_key != 0) {
                    fast_cache[fast_key] = f->second;
                }
                return f->second;
            }
            const uint32_t span = 0x200 + ((size + 15) & ~15u);
            if (next + span > kSize) {
                next = 0;
                cache.clear();
                fast_cache.clear();
                ++synth_generation;
            }
            const uint32_t addr = kBase + next;
            next += span;
            words[ptr_word] = addr + 0x200;
            for (uint32_t i = 0; i < 0x200; i += 4) {
                memory_.write32(addr + i, i / 4 < words.size() ? words[i / 4] : 0,
                                cpu.pc);
            }
            if (size != 0) {
                memory_.write_bytes(addr + 0x200, code, cpu.pc);
            }
            cache[h] = addr;
            if (synth_fast && fast_key != 0) {
                fast_cache[fast_key] = addr;
            }
            return addr;
        };
        // gx2lean copydl: in front of the SYNTH_FAST path. The fast path
        // copies the program bytes and hashes them on every call; this keeps
        // the bytes of each (words, program address, size) seen and compares
        // them with guest memory in place. Equal words + equal program bytes
        // = the object the fast path returns for them (same region
        // generation); anything else falls through to synth_inner.
        struct LeanSynth {
            std::vector<uint32_t> words;  // ptr word zeroed
            uint32_t prog{}, size{}, ptr_word{}, size_word{};
            std::vector<uint8_t> code;
            uint32_t addr{};
        };
        static std::unordered_map<uint64_t, std::vector<LeanSynth>> lean_synth;
        static uint64_t lean_synth_generation = 0;
        const auto synth = [&](std::vector<uint32_t> words, uint32_t size_word,
                               uint32_t ptr_word) -> uint32_t {
            const uint32_t prog = words[ptr_word];
            const uint32_t size =
                std::min<uint32_t>(words[size_word], pm4::kMaxProgramBytes);
            if (!(lean_copydl && synth_fast && size != 0)) {
                return synth_inner(std::move(words), size_word, ptr_word);
            }
            if (lean_synth_generation != synth_generation) {
                lean_synth.clear();
                lean_synth_generation = synth_generation;
            }
            std::vector<uint32_t> masked = words;
            masked[ptr_word] = 0;
            uint64_t key = 0x9E3779B97F4A7C15ull ^ size ^ (uint64_t{prog} << 32) ^
                           (uint64_t{ptr_word} << 20) ^ (uint64_t{size_word} << 26);
            for (const uint32_t w : masked) key = (key ^ w) * 0x100000001B3ull;
            auto& bucket = lean_synth[key];
            for (const auto& e : bucket) {
                if (e.prog != prog || e.size != size || e.ptr_word != ptr_word ||
                    e.size_word != size_word || e.words != masked) continue;
                size_t offset = 0;
                bool equal = true;
                const bool visited = memory_.visit_bytes(
                    prog, size, cpu.pc, [&](const uint8_t* p, size_t n) {
                        if (equal && std::memcmp(p, e.code.data() + offset, n) != 0)
                            equal = false;
                        offset += n;
                    });
                if (visited && equal && offset == size) return e.addr;
            }
            LeanSynth entry{masked, prog, size, ptr_word, size_word,
                            std::vector<uint8_t>(size), 0};
            memory_.read_bytes(prog, entry.code, cpu.pc);
            entry.addr = synth_inner(std::move(words), size_word, ptr_word);
            if (lean_synth_generation != synth_generation) {
                // the region wrapped inside synth_inner: older entries are stale
                lean_synth.clear();
                lean_synth_generation = synth_generation;
            }
            auto& slot = lean_synth[key];
            // a program buffer the game rewrites keeps a few recent versions
            if (slot.size() >= 8) slot.erase(slot.begin());
            slot.push_back(std::move(entry));
            if (lean_synth.size() > 8192) lean_synth.clear();
            return slot.back().addr;
        };
        const auto issue_shader = [&](const char* wanted, uint32_t object) {
            for (size_t index = lean_copydl ? lean_first_index(wanted) : 0;
                 index < display_list_handler_names_.size(); ++index) {
                if (display_list_handler_names_[index] != wanted) {
                    continue;
                }
                CPUContext issue = cpu;
                issue.gpr[3] = object;
                if (trace) {
                    std::fprintf(stderr, "PM4-ISSUE %s obj=%08X dl=%08X\n",
                                 wanted, object, list);
                }
                if (!record_display_list_command(
                        static_cast<uint32_t>(index + 1), issue)) {
                    display_list_handlers_[index](issue, memory_);
                }
                return true;
            }
            return false;
        };
        bool any = false;
        if (auto vs = pm4::synth_vertex(decoded)) {  // SQ_PGM_START_VS block
            any |= issue_shader("GX2SetVertexShader",
                                synth(vs->words, vs->size_word, vs->ptr_word));
        }
        if (auto ps = pm4::synth_pixel(decoded)) {  // SQ_PGM_START_PS block
            const auto& w = ps->words;
            if (trace) {
                std::fprintf(stderr, "PM4-PS list=%08X prog=%08X size=%X res0=%X ps_in=%X/%X nin=%u prog:",
                             list, w[0xA8 / 4], w[0xA4 / 4], w[0], w[2], w[3], w[4]);
                for (uint32_t o = 0; o < std::min<uint32_t>(w[0xA4 / 4], 0x200); o += 4) {
                    std::fprintf(stderr, " %08X", memory_.read32(w[0xA8 / 4] + o, cpu.pc));
                }
                std::fputc('\n', stderr);
            }
            any |= issue_shader("GX2SetPixelShader",
                                synth(ps->words, ps->size_word, ps->ptr_word));
        }
        if (auto fs = pm4::synth_fetch(decoded)) {  // SQ_PGM_START_FS block
            any |= issue_shader("GX2SetFetchShader",
                                synth(fs->words, fs->size_word, fs->ptr_word));
        }
        if (trace) {
            std::fprintf(stderr, "PM4-DL list=%08X bytes=%u regs=%zu bad=%d\n",
                         list, bytes, ctx.size(), bad);
        }
        return any;
    };
    const auto call_display_list = [this, apply_patched_shader_list](CPUContext& cpu, GuestMemory&) {
        memory_.validate_range(cpu.gpr[3], cpu.gpr[4], cpu.pc,
                               MemoryAccess::read);
        if (NWII_CACHED_GETENV("NWIIU_DL_TRACE") != nullptr) {
            std::fprintf(stderr, "DLCALL address=%08X size=%u\n", cpu.gpr[3],
                         cpu.gpr[4]);
        }
        if (recorded_display_lists_.find(cpu.gpr[3]) ==
            recorded_display_lists_.end()) {
            CPUContext issue = cpu;
            apply_patched_shader_list(issue);
        }
        ++stat_display_list_calls_;
        replay_display_list(cpu.gpr[3], cpu.gpr[4], cpu.pc);
        return HleAction::return_to_lr;
    };
    runtime.register_handler("gx2", "GX2CallDisplayList", call_display_list);
    runtime.register_handler("gx2", "GX2DirectCallDisplayList",
                             call_display_list);
    runtime.register_handler(
        "gx2", "GX2CopyDisplayList",
        [this, apply_patched_shader_list](CPUContext& cpu, GuestMemory&) {
            memory_.validate_range(cpu.gpr[3], cpu.gpr[4], cpu.pc,
                                   MemoryAccess::read);
            {
                CPUContext issue = cpu;
                apply_patched_shader_list(issue);
            }
            if (NWII_CACHED_GETENV("NWIIU_DL_TRACE") != nullptr) {
                std::fprintf(stderr, "DLCOPY address=%08X size=%u\n",
                             cpu.gpr[3], cpu.gpr[4]);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2BeginDisplayListEx",
        [this](CPUContext& cpu, GuestMemory&) {
            if (cpu.gpr[4] > 0x10000000u) {
                std::fprintf(stderr,
                             "INVALIDDL address=%08X size=%08X lr=%08X\n",
                             cpu.gpr[3], cpu.gpr[4], cpu.lr);
            }
            memory_.validate_range(cpu.gpr[3], cpu.gpr[4], cpu.pc,
                                   MemoryAccess::write);
            auto& display_list = current_display_list();
            const uint32_t core =
                machine_ == nullptr ? 0 : machine_->current_core_id();
            if (!display_list.active && machine_ != nullptr) {
                machine_->pin_current_core();
            }
            auto& commands = recording_display_lists_[core];
            if (display_list.active) {
                if (display_list.depth == display_list.stack.size()) {
                    throw GuestFault("GX2 display list nesting too deep",
                                     cpu.gpr[3], cpu.gpr[4], cpu.pc,
                                     MemoryAccess::write);
                }
                recording_display_list_stack_[core][display_list.depth] =
                    std::move(commands);
                display_list.stack[display_list.depth++] = {
                    display_list.address,
                    display_list.capacity,
                    display_list.size,
                    display_list.profiling};
            }
            commands.clear();
            display_list.active = true;
            display_list.address = cpu.gpr[3];
            display_list.capacity = cpu.gpr[4];
            display_list.size = 0;
            display_list.profiling = cpu.gpr[5] != 0;
            if (cpu.gpr[4] == 0x1000u &&
                NWII_CACHED_GETENV("NWIIU_DL_TRACE") != nullptr) {
                std::fprintf(stderr,
                             "DL_BEGIN address=%08X capacity=%08X "
                             "core=%u pc=%08X lr=%08X\n",
                             cpu.gpr[3], cpu.gpr[4], core, cpu.pc, cpu.lr);
            }
            if (NWII_CACHED_GETENV("NWIIU_DL_TRACE") != nullptr) {
                std::fprintf(stderr, "DLBEGIN address=%08X capacity=%u\n",
                             cpu.gpr[3], cpu.gpr[4]);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2GetCurrentDisplayList",
        [this](CPUContext& cpu, GuestMemory&) {
            if (NWII_CACHED_GETENV("NWIIU_DL_NAMES") != nullptr) {
                std::fprintf(stderr, "DLGETCUR lr=%08X\n", cpu.lr);
            }
            auto& display_list = current_display_list();
            if (!display_list.active) {
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            }
            const uint32_t out_address = cpu.gpr[3];
            const uint32_t out_capacity = cpu.gpr[4];
            if (out_address != 0) {
                memory_.validate_range(out_address, 4, cpu.pc,
                                       MemoryAccess::write);
            }
            if (out_capacity != 0) {
                memory_.validate_range(out_capacity, 4, cpu.pc,
                                       MemoryAccess::write);
            }
            if (out_address != 0) {
                write_be32(memory_, out_address, display_list.address, cpu.pc);
            }
            if (out_capacity != 0) {
                write_be32(memory_, out_capacity, display_list.capacity,
                           cpu.pc);
            }
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2GetDisplayListWriteStatus",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = current_display_list().active ? 1 : 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2EndDisplayList",
        [this](CPUContext& cpu, GuestMemory&) {
            auto& display_list = current_display_list();
            const uint32_t size = display_list.size;
            flightrec::rec_verbose(flightrec::EvDlRecord, display_list.address, size,
                           display_list.capacity);
            if (display_list.capacity == 0x1000u &&
                NWII_CACHED_GETENV("NWIIU_DL_TRACE") != nullptr) {
                std::fprintf(stderr,
                             "DL_END address=%08X capacity=%08X used=%08X "
                             "core=%u pc=%08X lr=%08X\n",
                             display_list.address, display_list.capacity,
                             size,
                             machine_ == nullptr ? 0 : machine_->current_core_id(),
                             cpu.pc, cpu.lr);
            }
            if (size > 0x100000u &&
                NWII_CACHED_GETENV("NWIIU_POOL_TRACE") != nullptr) {
                std::fprintf(stderr,
                             "LARGEDL address=%08X capacity=%08X size=%08X\n",
                             display_list.address, display_list.capacity,
                             size);
            }
            const uint32_t core =
                machine_ == nullptr ? 0 : machine_->current_core_id();
            auto& commands = recording_display_lists_[core];
            uint64_t payload_size = 0;
            uint64_t indexless_payload_size = 0;
            uint32_t max_index_size = 0;
            const bool lean_end = gx2lean::on(gx2lean::kRecord);
            for (const auto& command : commands) {
                if (!command.data.empty()) {
                    payload_size = (payload_size + 15) & ~uint64_t{15};
                    payload_size += command.data.size();
                    if (lean_end ? display_list_payload_arg_[command.command - 1] ==
                                       PayloadArg::indices_r6
                                 : display_list_handler_names_[command.command - 1] ==
                                       "GX2DrawIndexedEx") {
                        max_index_size = std::max(max_index_size,
                            static_cast<uint32_t>(command.data.size()));
                    } else {
                        indexless_payload_size =
                            (indexless_payload_size + 15) & ~uint64_t{15};
                        indexless_payload_size += command.data.size();
                    }
                }
            }
            if (payload_size > kDisplayListReplayScratchSize - 0x1000) {
                throw GuestFault("GX2 display list payload is too large",
                                 kDisplayListReplayScratch + 0x1000,
                                 payload_size, cpu.pc, MemoryAccess::write);
            }
            // Recorded bytes already live in commands. Reserve guest replay
            // storage only when called: scene preparation records many lists
            // which may never be submitted.
            uint32_t replay_address = 0, replay_capacity = 0;
            if (const auto old = recorded_display_lists_.find(display_list.address);
                old != recorded_display_lists_.end()) {
                replay_address = old->second.replay_address;
                replay_capacity = old->second.replay_capacity;
            }
            if (lean_end) {
                // gx2lean record: one map lookup; the stored list gets an
                // exact-size copy and the recording buffer keeps its capacity
                // for the next list on this core (no regrowth from zero).
                std::vector<RecordedDisplayListCommand> finished;
                finished.reserve(commands.size());
                std::move(commands.begin(), commands.end(),
                          std::back_inserter(finished));
                commands.clear();
                auto& entry = recorded_display_lists_[display_list.address];
                entry = {size, display_list.capacity, replay_address,
                         replay_capacity, std::move(finished)};
                entry.payload_size = static_cast<uint32_t>(payload_size);
                entry.indexless_payload_size =
                    static_cast<uint32_t>(indexless_payload_size);
                entry.max_index_size = max_index_size;
                entry.last_used = state_.swap_count;
                entry.recorded_swap = state_.swap_count;
            } else {
            recorded_display_lists_[display_list.address] = {
                size, display_list.capacity, replay_address, replay_capacity,
                std::move(commands)};
            recorded_display_lists_[display_list.address].payload_size =
                static_cast<uint32_t>(payload_size);
            recorded_display_lists_[display_list.address].indexless_payload_size =
                static_cast<uint32_t>(indexless_payload_size);
            recorded_display_lists_[display_list.address].max_index_size = max_index_size;
            if (render_live_ && replay_capacity != 0) {
                recorded_display_lists_[display_list.address].live_barrier =
                    live_ticket_();
            }
            recorded_display_lists_[display_list.address].last_used =
                state_.swap_count;
            recorded_display_lists_[display_list.address].recorded_swap =
                state_.swap_count;
            }
            ++stat_lists_recorded_;
            retire_stale_display_lists();
            if (NWII_CACHED_GETENV("NWIIU_DL_ARENA_STATS") != nullptr) {
                static uint64_t last_report = std::numeric_limits<uint64_t>::max();
                if (last_report == std::numeric_limits<uint64_t>::max() ||
                    state_.swap_count - last_report >= 300) {
                    last_report = state_.swap_count;
                    uint64_t live = 0, payload = 0, free = 0;
                    uint32_t largest = 0;
                    for (const auto& [address, list] : recorded_display_lists_) {
                        (void)address;
                        live += list.replay_capacity;
                        for (const auto& command : list.commands) {
                            if (!command.data.empty()) {
                                payload = (payload + 15) & ~uint64_t{15};
                                payload += command.data.size();
                            }
                        }
                    }
                    arena_for_each_free([&](uint32_t bytes, uint32_t) {
                        free += bytes;
                        largest = std::max(largest, bytes);
                    });
                    std::fprintf(stderr,
                        "DL-ARENA swap=%llu cursor=%u lists=%zu live=%llu "
                        "payload=%llu free=%llu largest=%u\n",
                        static_cast<unsigned long long>(state_.swap_count),
                        replay_data_cursor_, recorded_display_lists_.size(),
                        static_cast<unsigned long long>(live),
                        static_cast<unsigned long long>(payload),
                        static_cast<unsigned long long>(free), largest);
                }
            }
            if (NWII_CACHED_GETENV("NWIIU_DL_TRACE") != nullptr) {
                std::fprintf(stderr, "DLEND size=%u\n", size);
            }
            if (display_list.depth != 0) {
                const auto outer = display_list.stack[--display_list.depth];
                commands = std::move(
                    recording_display_list_stack_[core][display_list.depth]);
                display_list.address = outer.address;
                display_list.capacity = outer.capacity;
                display_list.size = outer.size;
                display_list.profiling = outer.profiling;
            } else {
                display_list.active = false;
                display_list.address = 0;
                display_list.capacity = 0;
                display_list.size = 0;
                display_list.profiling = false;
                commands.clear();
                if (machine_ != nullptr) {
                    machine_->unpin_current_core();
                }
            }
            cpu.gpr[3] = size;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetVertexShader",
        [this](CPUContext& cpu, GuestMemory&) {
            bind_shader(memory_, cpu.gpr[3], 0x134, cpu.pc,
                        state_.vertex_shader_address);
            if (NWII_CACHED_GETENV("NWIIU_SHADER_SET_TRACE") != nullptr) std::fprintf(stderr, "SHSET VS=%08X draws=%llu pc=%08X lr=%08X\n", cpu.gpr[3], static_cast<unsigned long long>(state_.draw_count), cpu.pc, cpu.lr);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetPixelShader",
        [this](CPUContext& cpu, GuestMemory&) {
            bind_shader(memory_, cpu.gpr[3], 0xE8, cpu.pc,
                        state_.pixel_shader_address);
            if (alpha_log_window(state_.draw_count))
                std::fprintf(stderr, "ALPHA-PS PS=%08X at_valid=%d en=%u func=%u draws=%llu\n", cpu.gpr[3],
                             state_.alpha_test.valid ? 1 : 0, state_.alpha_test.args[0],
                             state_.alpha_test.args[1], static_cast<unsigned long long>(state_.draw_count));
            if (NWII_CACHED_GETENV("NWIIU_SHADER_SET_TRACE") != nullptr) std::fprintf(stderr, "SHSET PS=%08X draws=%llu pc=%08X lr=%08X\n", cpu.gpr[3], static_cast<unsigned long long>(state_.draw_count), cpu.pc, cpu.lr);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetFetchShader",
        [this](CPUContext& cpu, GuestMemory&) {
            bind_shader(memory_, cpu.gpr[3], 0x20, cpu.pc,
                        state_.fetch_shader_address);
            if (NWII_CACHED_GETENV("NWIIU_SHADER_SET_TRACE") != nullptr) std::fprintf(stderr, "SHSET FS=%08X draws=%llu pc=%08X lr=%08X\n", cpu.gpr[3], static_cast<unsigned long long>(state_.draw_count), cpu.pc, cpu.lr);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetPixelSampler",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t id = cpu.gpr[4];
            if (id >= state_.pixel_sampler_addresses.size()) {
                throw GuestFault("invalid GX2 pixel sampler id", id, 4,
                                 cpu.pc, MemoryAccess::read);
            }
            memory_.validate_range(cpu.gpr[3], 0x0C, cpu.pc,
                                   MemoryAccess::read);
            // zgfx3 NWIIU_SAMPLER_VALUE: bind the words of call time (the
            // hardware call writes the sampler registers at once)
            const bool by_value = sampler_value_enabled();
            if (!by_value && !sampler_value_log_enabled()) {
                state_.pixel_sampler_addresses[id] = cpu.gpr[3];
                return HleAction::return_to_lr;
            }
            if (by_value && !sampler_value_mapped_) {
                try {
                    memory_.validate_range(kSamplerValueBase, kSamplerValueSize, 0,
                                           MemoryAccess::write);
                } catch (const GuestFault&) {
                    memory_.map(kSamplerValueBase, kSamplerValueSize, {true, true, false});
                }
                sampler_value_mapped_ = true;
            }
            const auto read_words = [this, pc = cpu.pc](uint32_t at) {
                SamplerWords w{};
                for (uint32_t k = 0; k < kSamplerValueWords; ++k)
                    w[k] = memory_.read32(at + 4 * k, pc);
                return w;
            };
            const auto write_words = [this, pc = cpu.pc](uint32_t at, const SamplerWords& w) {
                for (uint32_t k = 0; k < kSamplerValueWords; ++k)
                    memory_.write32(at + 4 * k, w[k], pc);
            };
            state_.pixel_sampler_addresses[id] = sampler_value_bind(
                by_value, sampler_value_, id, state_.pixel_sampler_addresses[id], cpu.gpr[3],
                read_words(cpu.gpr[3]), read_words, write_words);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2CalcColorBufferAuxInfo",
        [this](CPUContext& cpu, GuestMemory&) {
            memory_.validate_range(cpu.gpr[3], kColorBufferSize, cpu.pc,
                                   MemoryAccess::write);
            write_be32(memory_, cpu.gpr[3] + 0x84, 0x800, cpu.pc);
            if (cpu.gpr[4] != 0) {
                write_be32(memory_, cpu.gpr[4], 0x800, cpu.pc);
            }
            if (cpu.gpr[5] != 0) {
                write_be32(memory_, cpu.gpr[5], 0x800, cpu.pc);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2CalcDepthBufferHiZInfo",
        [this](CPUContext& cpu, GuestMemory&) {
            calc_depth_buffer_hiz_info(memory_, cpu);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2CalcSurfaceSizeAndAlignment",
        [this](CPUContext& cpu, GuestMemory&) {
            calc_surface_size_and_alignment(memory_, cpu);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetSurfaceSwizzle",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t address = cpu.gpr[3] + 0x34;
            memory_.validate_range(address, 4, cpu.pc, MemoryAccess::write);
            const uint32_t value =
                (read_be32(memory_, address, cpu.pc) & 0xFFFF00FF) |
                (cpu.gpr[4] << 8);
            write_be32(memory_, address, value, cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2CopySurface", [this](CPUContext& cpu, GuestMemory&) {
            // When called from a display list this must run in replay order,
            // after the draws whose output the copy is meant to consume.
            // GPU-resident source: the renderer copies on the GPU and the
            // guest-memory copy (8-10 ms/swap in Color Splash) is skipped.
            // color[] = srcMip, srcSlice, dstMip, dstSlice (wwhd4: traces)
            if (surface_op({Gx2SurfaceOp::Kind::copy, cpu.gpr[3], cpu.gpr[6],
                            0,
                            cpu.gpr[4] | cpu.gpr[5] | cpu.gpr[7] |
                                cpu.gpr[8],
                            {cpu.gpr[4], cpu.gpr[5], cpu.gpr[7], cpu.gpr[8]},
                            cpu.pc})) {
                return HleAction::return_to_lr;
            }
            flush_lazy_scan_all();
            copy_surface(memory_, cpu);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2ConvertDepthBufferToTextureSurface",
        [this](CPUContext& cpu, GuestMemory&) {
            // pmfix NWIIU_DEPTH_COPY: GPU-resident depth -> texture surface
            // copy (the post effects sample the copy), guest RAM copy skipped.
            if (surface_op({Gx2SurfaceOp::Kind::copy_depth, cpu.gpr[3],
                            cpu.gpr[4], 0, cpu.gpr[5] | cpu.gpr[6], {}, cpu.pc})) {
                return HleAction::return_to_lr;
            }
            flush_lazy_scan_all();
            convert_depth_buffer_to_texture_surface(memory_, cpu);
            return HleAction::return_to_lr;
        });
    for (const char* symbol :
         {"GX2ExpandAAColorBuffer", "GX2ExpandColorBuffer",
          "GX2ExpandDepthBuffer",
          "GX2InitHiStencilInfoRegs"}) {
        runtime.register_handler(
            "gx2", symbol,
            [](CPUContext&, GuestMemory&) {
                return HleAction::return_to_lr;
            });
    }
    runtime.register_handler(
        "gx2", "GX2InitDepthBufferHiZEnable",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t info = cpu.gpr[3] + 0x98;
            memory_.validate_range(info, 4, cpu.pc, MemoryAccess::write);
            uint32_t value = read_be32(memory_, info, cpu.pc);
            value = cpu.gpr[4] != 0 ? value | (1u << 25)
                                    : value & ~(1u << 25);
            write_be32(memory_, info, value, cpu.pc);
            return HleAction::return_to_lr;
        });
    const auto shader_gprs = [this](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = read_be32(memory_, cpu.gpr[3], cpu.pc) & 0xFFu;
        return HleAction::return_to_lr;
    };
    for (const char* symbol : std::array{
             "GX2GetPixelShaderGPRs", "GX2GetVertexShaderGPRs",
             "GX2GetGeometryShaderGPRs"}) {
        runtime.register_handler("gx2", symbol, shader_gprs);
    }
    const auto shader_stack_entries = [this](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] =
            (read_be32(memory_, cpu.gpr[3], cpu.pc) >> 8) & 0xFFu;
        return HleAction::return_to_lr;
    };
    for (const char* symbol : std::array{
             "GX2GetPixelShaderStackEntries",
             "GX2GetVertexShaderStackEntries",
             "GX2GetGeometryShaderStackEntries"}) {
        runtime.register_handler("gx2", symbol, shader_stack_entries);
    }
    runtime.register_handler(
        "gx2", "GX2InitTextureRegs",
        [this](CPUContext& cpu, GuestMemory&) {
            init_texture_regs(memory_, cpu);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2CalcTVSize", [this](CPUContext& cpu, GuestMemory&) {
            memory_.validate_range(cpu.gpr[6], 4, cpu.pc,
                                   MemoryAccess::write);
            memory_.validate_range(cpu.gpr[7], 4, cpu.pc,
                                   MemoryAccess::write);
            const auto result =
                calculate_tv_scan_buffer(cpu.gpr[3], cpu.gpr[4], cpu.gpr[5]);
            if (const auto* error = std::get_if<LatteSurfaceError>(&result)) {
                throw GuestFault(surface_error_reason("GX2CalcTVSize", *error),
                                 cpu.gpr[3], 12, cpu.pc, MemoryAccess::read);
            }
            const auto& layout = std::get<LatteScanBufferLayout>(result);
            write_be32(memory_, cpu.gpr[6], layout.size, cpu.pc);
            write_be32(memory_, cpu.gpr[7], layout.alignment, cpu.pc);
            // wwhd4: the TV render mode a title asks for (rare call; WWHD 720p vs Cemu 1080p)
            std::fprintf(stderr, "GX2-TV CalcTVSize mode=%u (%ux%u) format=%X buffering=%u lr=%08X\n",
                         cpu.gpr[3], layout.width, layout.height, cpu.gpr[4], cpu.gpr[5], cpu.lr);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2CalcDRCSize", [this](CPUContext& cpu, GuestMemory&) {
            memory_.validate_range(cpu.gpr[6], 4, cpu.pc,
                                   MemoryAccess::write);
            memory_.validate_range(cpu.gpr[7], 4, cpu.pc,
                                   MemoryAccess::write);
            const auto result =
                calculate_drc_scan_buffer(cpu.gpr[3], cpu.gpr[4], cpu.gpr[5]);
            if (const auto* error = std::get_if<LatteSurfaceError>(&result)) {
                throw GuestFault(surface_error_reason("GX2CalcDRCSize", *error),
                                 cpu.gpr[3], 12, cpu.pc, MemoryAccess::read);
            }
            const auto& layout = std::get<LatteScanBufferLayout>(result);
            write_be32(memory_, cpu.gpr[6], layout.size, cpu.pc);
            write_be32(memory_, cpu.gpr[7], layout.alignment, cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetTVBuffer", [this](CPUContext& cpu, GuestMemory&) {
            const auto result =
                calculate_tv_scan_buffer(cpu.gpr[5], cpu.gpr[6], cpu.gpr[7]);
            if (const auto* error = std::get_if<LatteSurfaceError>(&result)) {
                throw GuestFault(surface_error_reason("GX2SetTVBuffer", *error),
                                 cpu.gpr[5], 12, cpu.pc, MemoryAccess::read);
            }
            const auto& layout = std::get<LatteScanBufferLayout>(result);
            if (cpu.gpr[4] != layout.size) {
                throw GuestFault("invalid GX2 TV scan-buffer size", cpu.gpr[3],
                                 cpu.gpr[4], cpu.pc, MemoryAccess::write);
            }
            memory_.validate_range(cpu.gpr[3], cpu.gpr[4], cpu.pc,
                                   MemoryAccess::write);
            flush_lazy_scan_target(0);
            std::fprintf(stderr, "GX2-TV SetTVBuffer mode=%u (%ux%u) format=%X buffering=%u lr=%08X\n",
                         cpu.gpr[5], layout.width, layout.height, cpu.gpr[6], cpu.gpr[7], cpu.lr);
            state_.tv_scan_buffer = {
                true,         cpu.gpr[3],   cpu.gpr[4],
                cpu.gpr[5],   cpu.gpr[6],   cpu.gpr[7],
                layout.width, layout.height, layout.width,
            };
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetDRCBuffer", [this](CPUContext& cpu, GuestMemory&) {
            const auto result =
                calculate_drc_scan_buffer(cpu.gpr[5], cpu.gpr[6], cpu.gpr[7]);
            if (const auto* error = std::get_if<LatteSurfaceError>(&result)) {
                throw GuestFault(surface_error_reason("GX2SetDRCBuffer", *error),
                                 cpu.gpr[5], 12, cpu.pc, MemoryAccess::read);
            }
            const auto& layout = std::get<LatteScanBufferLayout>(result);
            if (cpu.gpr[4] != layout.size) {
                throw GuestFault("invalid GX2 DRC scan-buffer size", cpu.gpr[3],
                                 cpu.gpr[4], cpu.pc, MemoryAccess::write);
            }
            memory_.validate_range(cpu.gpr[3], cpu.gpr[4], cpu.pc,
                                   MemoryAccess::write);
            flush_lazy_scan_target(1);
            state_.drc_scan_buffer = {
                true,       cpu.gpr[3], cpu.gpr[4], cpu.gpr[5], cpu.gpr[6],
                cpu.gpr[7], 854,        480,        layout.width,
            };
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetTVEnable", [this](CPUContext& cpu, GuestMemory&) {
            state_.tv_enabled = cpu.gpr[3] != 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetDRCEnable", [this](CPUContext& cpu, GuestMemory&) {
            state_.drc_enabled = cpu.gpr[3] != 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2CopyColorBufferToScanBuffer",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t target = cpu.gpr[4];
            if (target != 1 && target != 4) {
                throw GuestFault("invalid GX2 scan target", target, 4, cpu.pc,
                                 MemoryAccess::read);
            }
            memory_.validate_range(cpu.gpr[3], kColorBufferSize, cpu.pc,
                                   MemoryAccess::read);
            memory_.validate_range(cpu.gpr[3], kColorBufferSize, cpu.pc,
                                   MemoryAccess::write);
            if (read_be32(memory_, cpu.gpr[3] + 0x7C, cpu.pc) == 0) {
                write_be32(memory_, cpu.gpr[3] + 0x7C, 1, cpu.pc);
            }
            // wwhd8 NWIIU_SCAN_SKIP_DRC_GUEST=1: the GamePad scan target is
            // not written to guest memory (only the renderer-side copy, which
            // NWIIU_SCAN_SKIP_DRC skips as well). GX2GetLastFrame(DRC) then
            // reports "no frame" and logs once so a title that reads it shows up.
            const bool skip_drc_guest =
                std::getenv("NWIIU_SCAN_SKIP_DRC_GUEST") != nullptr;
            if (!(skip_drc_guest && target == 4)) {
                copy_color_buffer_to_scan(
                    cpu.gpr[3],
                    target == 1 ? state_.tv_scan_buffer : state_.drc_scan_buffer,
                    cpu.pc, target == 1 ? 0 : 1);
            }
            state_.last_scan_copy = {true, {cpu.gpr[3], target}};
            ++state_.scan_copy_count;
            notify(Gx2Event::copy_scan_buffer);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2GetLastFrame", [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t target = cpu.gpr[3];
            if (target == 4 &&
                std::getenv("NWIIU_SCAN_SKIP_DRC_GUEST") != nullptr) {
                static bool logged = false;
                if (!logged) {
                    logged = true;
                    std::fprintf(stderr,
                                 "GX2GetLastFrame(DRC) with SKIP_DRC_GUEST\n");
                }
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            }
            const Gx2ScanBufferState* scan =
                target == 1 ? &state_.tv_scan_buffer
                : target == 4 ? &state_.drc_scan_buffer
                              : nullptr;
            if (scan == nullptr || !scan->valid || scan->width == 0 ||
                scan->height == 0 || scan->pitch < scan->width ||
                scan->format != 0x1A) {
                // wwhd4: say once that a title asked and got "no frame"
                // (e.g. an sRGB 0x41A TV buffer); behaviour unchanged.
                static bool logged = false;
                if (!logged) {
                    logged = true;
                    std::fprintf(stderr,
                                 "GX2GetLastFrame(%u): no frame (valid=%d format=%X)\n",
                                 target, scan != nullptr && scan->valid ? 1 : 0,
                                 scan != nullptr ? scan->format : 0u);
                }
                cpu.gpr[3] = 0;
                return HleAction::return_to_lr;
            }

            const uint64_t image_size =
                static_cast<uint64_t>(scan->pitch) * scan->height * 4;
            if (image_size > scan->size ||
                image_size > std::numeric_limits<uint32_t>::max()) {
                throw GuestFault("invalid GX2 last-frame buffer layout",
                                 scan->address, scan->size, cpu.pc,
                                 MemoryAccess::read);
            }

            // pmgmem: the returned texture points at the guest scan bytes;
            // flush, and keep this target eager from now on (the title may
            // hold the texture and expect fresh bytes every frame).
            if (lazy_scan_[target == 1 ? 0 : 1].active ||
                !lazy_scan_sticky_[target == 1 ? 0 : 1]) {
                flush_lazy_scan_target(target == 1 ? 0 : 1);
                if (scan_guest_lazy_level() >= 1 &&
                    !lazy_scan_sticky_[target == 1 ? 0 : 1]) {
                    lazy_scan_sticky_[target == 1 ? 0 : 1] = true;
                    std::fprintf(stderr,
                                 "[gx2] GX2GetLastFrame(%u): scan target now "
                                 "eager (NWIIU_SCAN_GUEST_LAZY)\n",
                                 target);
                }
            }
            const uint32_t texture = cpu.gpr[4];
            memory_.validate_range(texture, kTextureSize, cpu.pc,
                                   MemoryAccess::write);
            memory_.validate_range(scan->address,
                                   static_cast<uint32_t>(image_size), cpu.pc,
                                   MemoryAccess::read);
            constexpr std::array<uint8_t, 4> zeros{};
            memory_.fill(texture, kTextureSize, zeros, cpu.pc);

            write_be32(memory_, texture + 0x00, 1, cpu.pc);  // Texture2D
            write_be32(memory_, texture + 0x04, scan->width, cpu.pc);
            write_be32(memory_, texture + 0x08, scan->height, cpu.pc);
            write_be32(memory_, texture + 0x0C, 1, cpu.pc);  // depth
            write_be32(memory_, texture + 0x10, 1, cpu.pc);  // mip levels
            write_be32(memory_, texture + 0x14, scan->format, cpu.pc);
            write_be32(memory_, texture + 0x1C, 1, cpu.pc);  // texture use
            write_be32(memory_, texture + 0x20,
                       static_cast<uint32_t>(image_size), cpu.pc);
            write_be32(memory_, texture + 0x24, scan->address, cpu.pc);
            write_be32(memory_, texture + 0x30, 1, cpu.pc);  // linear aligned
            write_be32(memory_, texture + 0x38, 0x100, cpu.pc);
            write_be32(memory_, texture + 0x3C, scan->pitch, cpu.pc);
            write_be32(memory_, texture + 0x78, 1, cpu.pc);  // view mip count
            write_be32(memory_, texture + 0x80, 1, cpu.pc);  // view slice count
            write_be32(memory_, texture + 0x84, 0x00010203, cpu.pc);

            CPUContext texture_cpu = cpu;
            texture_cpu.gpr[3] = texture;
            init_texture_regs(memory_, texture_cpu);
            cpu.gpr[3] = 1;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetDefaultAllocator",
        [this](CPUContext& cpu, GuestMemory&) {
            // Cemu GX2_Memory.cpp stores these two callback pointers as-is.
            state_.default_allocator = {true, {cpu.gpr[3], cpu.gpr[4]}};
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetSpecialState", [this](CPUContext& cpu, GuestMemory&) {
            state_.special_state = {true, {cpu.gpr[3], cpu.gpr[4]}};
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetTVScale", [this](CPUContext& cpu, GuestMemory&) {
            state_.tv_scale = {true, {cpu.gpr[3], cpu.gpr[4]}};
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetDRCScale", [this](CPUContext& cpu, GuestMemory&) {
            state_.drc_scale = {true, {cpu.gpr[3], cpu.gpr[4]}};
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetSwapInterval", [this](CPUContext& cpu, GuestMemory&) {
            state_.swap_interval = cpu.gpr[3];
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2TempGetGPUVersion",
        [](CPUContext& cpu, GuestMemory&) {
            // Decaf gx2_temp.cpp: GX2TempGetGPUVersion() returns literal 2
            // (GPU7/Latte revision). WUT gx2/temp.h: no args, no out pointer.
            cpu.gpr[3] = 2;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2Invalidate", [this](CPUContext& cpu, GuestMemory&) {
            // Decaf gx2_memory.cpp: mode 0 (NONE) returns immediately; other
            // modes align the size up to 0x100 and issue CPU cache flush /
            // GPU SurfaceSync. With a unified-memory HLE and no PM4 execution,
            // this is a coherency hint: validate the buffer range and record
            // the invalidation. No guest memory is written and no PM4 packet
            // is emitted.
            const uint32_t mode = cpu.gpr[3];
            const uint32_t buffer = cpu.gpr[4];
            const uint32_t size = cpu.gpr[5];
            if (mode == 0) {
                return HleAction::return_to_lr;
            }
            // Full-range sentinel (-1) flushes everything in Decaf; a bounded
            // request validates only the exact range the guest asked to be
            // made coherent (0x100 alignment is an internal cache detail).
            if (size != 0xFFFFFFFFu && size != 0) {
                memory_.validate_range(buffer, size, cpu.pc,
                                       MemoryAccess::read);
            }
            const uint32_t aligned = (size == 0xFFFFFFFFu)
                                         ? size
                                         : ((size + 0xFFu) & ~0xFFu);
            state_.last_invalidate = {
                true, state_.last_invalidate.count + 1, mode, buffer, size,
                aligned};
            state_.invalidate_ring[state_.invalidate_seq %
                                   state_.invalidate_ring.size()] = {
                mode, buffer, size};
            ++state_.invalidate_seq;
            // Let the renderer evict cached texture uploads covering this
            // range; CPU-rendered layers (fonts, 2D UI) are re-uploaded on
            // the next sample after the guest rewrites them.
            surface_op({Gx2SurfaceOp::Kind::invalidate, buffer, size, mode, 0});
            if (size != 0) {
                pending_texture_invalidates_.emplace_back(buffer, size);
            } else if ((mode & 0x2u) != 0) {  // TEXTURE, no usable range
                pending_texture_recheck_ = true;
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2CalcFetchShaderSizeEx",
        [](CPUContext& cpu, GuestMemory&) {
            // Pure sizing calculator: attribs=r3, type=r4, mode=r5. No guest
            // memory access. Only the NoTessellation path is reached by the
            // title; tessellated fetch shaders are unimplemented and must
            // fault loudly rather than return an unverified size.
            const uint32_t type = cpu.gpr[4];
            if (type != 0) {
                throw GuestFault("unsupported GX2 tessellated fetch-shader type",
                                 type, 4, cpu.pc, MemoryAccess::read);
            }
            cpu.gpr[3] = calc_fetch_shader_size(cpu.gpr[3]);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2InitFetchShaderEx",
        [this](CPUContext& cpu, GuestMemory&) {
            init_fetch_shader(memory_, cpu);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2InitSampler",
        [this](CPUContext& cpu, GuestMemory&) {
            init_sampler(memory_, cpu);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2InitSamplerClamping",
        [this](CPUContext& cpu, GuestMemory&) {
            init_sampler_clamping(memory_, cpu);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2InitSamplerXYFilter",
        [this](CPUContext& cpu, GuestMemory&) {
            init_sampler_xy_filter(memory_, cpu);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2InitSamplerZMFilter",
        [this](CPUContext& cpu, GuestMemory&) {
            init_sampler_zm_filter(memory_, cpu);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2InitSamplerLOD",
        [this](CPUContext& cpu, GuestMemory&) {
            init_sampler_lod(memory_, cpu);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2InitSamplerDepthCompare",
        [this](CPUContext& cpu, GuestMemory&) {
            init_sampler_depth_compare(memory_, cpu);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2InitSamplerBorderType",
        [this](CPUContext& cpu, GuestMemory&) {
            init_sampler_border_type(memory_, cpu);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2CalcGeometryShaderInputRingBufferSize",
        [](CPUContext& cpu, GuestMemory&) {
            // Decaf gx2_shaders.cpp: returns ringItemSize * 16384 (uint32_t).
            // Pure calculator, no guest memory access.
            cpu.gpr[3] = cpu.gpr[3] * 16384u;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2CalcGeometryShaderOutputRingBufferSize",
        [](CPUContext& cpu, GuestMemory&) {
            // Decaf gx2_shaders.cpp: returns ringItemSize * 16384 (uint32_t),
            // identical to the input ring calculator. No guest memory access.
            cpu.gpr[3] = cpu.gpr[3] * 16384u;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2GetContextStateDisplayList",
        [this](CPUContext& cpu, GuestMemory&) {
            get_context_state_display_list(memory_, cpu);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetDepthStencilControl",
        [this](CPUContext& cpu, GuestMemory&) {
            const auto args = integer_arguments<13>(cpu, memory_, stack_arg_offset_);
            state_.depth_stencil = {true, args};
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetStencilMask",
        [this](CPUContext& cpu, GuestMemory&) {
            const auto args = integer_arguments<6>(cpu, memory_);
            state_.stencil_mask = {true, args};
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetPolygonControl",
        [this](CPUContext& cpu, GuestMemory&) {
            const auto args = integer_arguments<9>(cpu, memory_, stack_arg_offset_);
            state_.polygon_control = {true, args};
            if (polyofs_log_on()) {
                polyofs_log("GX2SetPolygonControl(offset enables 6-8)",
                            {static_cast<double>(args[6]), static_cast<double>(args[7]),
                             static_cast<double>(args[8])});
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetPolygonOffsetReg",
        [this](CPUContext& cpu, GuestMemory&) {
            memory_.validate_range(cpu.gpr[3], 5 * sizeof(uint32_t), cpu.pc,
                                   MemoryAccess::read);
            if (polyofs_log_on()) {
                std::vector<double> w;
                for (uint32_t i = 0; i < 5; ++i) w.push_back(memory_.read32(cpu.gpr[3] + 4 * i, cpu.pc));
                polyofs_log("GX2SetPolygonOffsetReg(words)", w);
            }
            // wwhd4: the register words (FRONT_SCALE x16, FRONT_OFFSET, BACK_SCALE
            // x16, BACK_OFFSET, CLAMP) stored like GX2SetPolygonOffset's floats.
            std::array<uint32_t, 5> words{};
            for (uint32_t i = 0; i < 5; ++i) words[i] = memory_.read32(cpu.gpr[3] + 4 * i, cpu.pc);
            const auto o = poly_offset_from_reg(words);
            state_.polygon_offset.args[0] = std::bit_cast<uint32_t>(o.front_offset);
            state_.polygon_offset.args[1] = std::bit_cast<uint32_t>(o.front_scale);
            state_.polygon_offset.args[2] = std::bit_cast<uint32_t>(o.back_offset);
            state_.polygon_offset.args[3] = std::bit_cast<uint32_t>(o.back_scale);
            state_.polygon_offset.args[4] = std::bit_cast<uint32_t>(o.clamp);
            state_.polygon_offset.valid = true;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetShaderModeEx",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.shader_mode = {true, integer_arguments<7>(cpu, memory_)};
            static uint32_t trace_count = 0;
            const uint64_t draw = state_.draw_count;
            if (NWII_CACHED_GETENV("NWIIU_UNIFORM_TRACE") != nullptr &&
                (trace_count++ < 32 || (draw >= 53500 && draw <= 53750))) {
                std::fprintf(
                    stderr,
                    "SHADER-MODE draw#%llu lr=%08X mode=%u vs_gpr=%u "
                    "vs_stack=%u gs_gpr=%u gs_stack=%u ps_gpr=%u ps_stack=%u "
                    "vs=%08X ps=%08X\n",
                    static_cast<unsigned long long>(draw), cpu.lr, cpu.gpr[3],
                    cpu.gpr[4], cpu.gpr[5], cpu.gpr[6], cpu.gpr[7], cpu.gpr[8],
                    cpu.gpr[9], state_.vertex_shader_address,
                    state_.pixel_shader_address);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetVertexUniformReg",
        [this](CPUContext& cpu, GuestMemory&) {
            set_uniform_registers(memory_, cpu.gpr[3], cpu.gpr[4], cpu.gpr[5],
                                  cpu.pc, state_.vertex_uniform_registers,
                                  state_.vertex_uniforms_valid);
            if (NWII_CACHED_GETENV("NWIIU_UNIFORM_TRACE") != nullptr &&
                cpu.gpr[3] < 20 && cpu.gpr[3] + cpu.gpr[4] > 12) {
                std::fprintf(
                    stderr,
                    "VS-UNIFORM draw#%llu lr=%08X data=%08X offset=%u count=%u "
                    "c3=%08X,%08X,%08X,%08X c4=%08X,%08X,%08X,%08X\n",
                    static_cast<unsigned long long>(state_.draw_count),
                    cpu.lr, cpu.gpr[5], cpu.gpr[3], cpu.gpr[4],
                    state_.vertex_uniform_registers[12],
                    state_.vertex_uniform_registers[13],
                    state_.vertex_uniform_registers[14],
                    state_.vertex_uniform_registers[15],
                    state_.vertex_uniform_registers[16],
                    state_.vertex_uniform_registers[17],
                    state_.vertex_uniform_registers[18],
                    state_.vertex_uniform_registers[19]);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetPixelUniformReg",
        [this](CPUContext& cpu, GuestMemory&) {
            set_uniform_registers(memory_, cpu.gpr[3], cpu.gpr[4], cpu.gpr[5],
                                  cpu.pc, state_.pixel_uniform_registers,
                                  state_.pixel_uniforms_valid);
            static uint32_t trace_count = 0;
            if (NWII_CACHED_GETENV("NWIIU_UNIFORM_TRACE") != nullptr &&
                trace_count++ < 32) {
                std::fprintf(
                    stderr,
                    "PS-UNIFORM draw#%llu lr=%08X data=%08X offset=%u "
                    "count=%u\n",
                    static_cast<unsigned long long>(state_.draw_count), cpu.lr,
                    cpu.gpr[5], cpu.gpr[3], cpu.gpr[4]);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetVertexUniformBlock",
        [this](CPUContext& cpu, GuestMemory&) {
            bind_uniform_block(memory_, cpu.gpr[3], cpu.gpr[4], cpu.gpr[5],
                               cpu.pc, state_.vertex_uniform_blocks);
            if (NWII_CACHED_GETENV("NWIIU_UNIFORM_TRACE") != nullptr) {
                std::fprintf(stderr,
                             "VS-BLOCK draw#%llu index=%u size=%u address=%08X",
                             static_cast<unsigned long long>(state_.draw_count),
                             cpu.gpr[3], cpu.gpr[4], cpu.gpr[5]);
                const uint32_t count = std::min<uint32_t>(cpu.gpr[4] / 4, 24);
                for (uint32_t index = 0; index < count; ++index) {
                    std::fprintf(stderr, " %08X",
                                 read_be32(memory_, cpu.gpr[5] + index * 4,
                                           cpu.pc));
                }
                std::fputc('\n', stderr);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetPixelUniformBlock",
        [this](CPUContext& cpu, GuestMemory&) {
            bind_uniform_block(memory_, cpu.gpr[3], cpu.gpr[4], cpu.gpr[5],
                               cpu.pc, state_.pixel_uniform_blocks);
            if (NWII_CACHED_GETENV("NWIIU_UNIFORM_TRACE") != nullptr) {
                std::fprintf(stderr,
                             "PS-BLOCK draw#%llu index=%u size=%u address=%08X\n",
                             static_cast<unsigned long long>(state_.draw_count),
                             cpu.gpr[3], cpu.gpr[4], cpu.gpr[5]);
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetGeometryUniformBlock",
        [](CPUContext&, GuestMemory&) {
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetPixelTexture",
        [this](CPUContext& cpu, GuestMemory&) {
            bind_texture(memory_, cpu.gpr[3], cpu.gpr[4], cpu.pc,
                         state_.pixel_texture_addresses);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetVertexTexture",
        [this](CPUContext& cpu, GuestMemory&) {
            bind_texture(memory_, cpu.gpr[3], cpu.gpr[4], cpu.pc,
                         state_.vertex_texture_addresses);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetAttribBuffer",
        [this](CPUContext& cpu, GuestMemory&) {
            static uint32_t trace_count = 0;
            if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr &&
                trace_count++ < 32) {
                std::fprintf(stderr,
                             "GX2_ATTR lr=%08X index=%u size=%08X stride=%u address=%08X\n",
                             cpu.lr, cpu.gpr[3], cpu.gpr[4], cpu.gpr[5],
                             cpu.gpr[6]);
            }
            bind_attrib_buffer(memory_, cpu.gpr[3], cpu.gpr[4], cpu.gpr[5],
                               cpu.gpr[6], cpu.pc, state_.attribute_buffers);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2DrawEx",
        [this](CPUContext& cpu, GuestMemory&) {
            static uint32_t trace_count = 0;
            if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr &&
                trace_count++ < 16) {
                std::fprintf(stderr,
                             "GX2_DRAW lr=%08X indexed=0 mode=%u count=%u attr0=%u/%08X/%u color0=%u/%08X\n",
                             cpu.lr, cpu.gpr[3], cpu.gpr[4],
                             state_.attribute_buffers[0].valid,
                             state_.attribute_buffers[0].address,
                             state_.attribute_buffers[0].stride,
                             state_.color_buffers[0].valid,
                             state_.color_buffers[0].args[0]);
            }
            state_.last_draw = {true, false, cpu.gpr[3], cpu.gpr[4], 0, 0,
                                cpu.gpr[5], cpu.gpr[6]};
            ++state_.draw_count;
            if (sampler_value_log_enabled()) sampler_value_census(cpu.pc);
            notify(Gx2Event::draw);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2DrawIndexedEx",
        [this](CPUContext& cpu, GuestMemory&) {
            static uint32_t trace_count = 0;
            if (NWII_CACHED_GETENV("NWIIU_RENDER_TRACE") != nullptr &&
                trace_count++ < 16) {
                std::fprintf(stderr,
                             "GX2_DRAW lr=%08X indexed=1 mode=%u count=%u attr0=%u/%08X/%u color0=%u/%08X\n",
                             cpu.lr, cpu.gpr[3], cpu.gpr[4],
                             state_.attribute_buffers[0].valid,
                             state_.attribute_buffers[0].address,
                             state_.attribute_buffers[0].stride,
                             state_.color_buffers[0].valid,
                             state_.color_buffers[0].args[0]);
            }
            const uint32_t index_type = cpu.gpr[5];
            uint32_t index_size = 0;
            if (index_type == 0 || index_type == 4) {
                index_size = 2;
            } else if (index_type == 1 || index_type == 9) {
                index_size = 4;
            } else {
                throw GuestFault("invalid GX2 index type", index_type, 4,
                                 cpu.pc, MemoryAccess::read);
            }
            const uint32_t count = cpu.gpr[4];
            if (count > std::numeric_limits<uint32_t>::max() / index_size) {
                throw GuestFault("invalid GX2 index range", cpu.gpr[6],
                                 count, cpu.pc, MemoryAccess::read);
            }
            memory_.validate_range(cpu.gpr[6], count * index_size, cpu.pc,
                                   MemoryAccess::read);
            state_.last_draw = {true, true, cpu.gpr[3], count, index_type,
                                cpu.gpr[6], cpu.gpr[7], cpu.gpr[8]};
            ++state_.draw_count;
            if (sampler_value_log_enabled()) sampler_value_census(cpu.pc);
            notify(Gx2Event::draw);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetColorControl",
        [this](CPUContext& cpu, GuestMemory&) {
            const auto args = integer_arguments<4>(cpu, memory_);
            state_.color_control = {true, args};
            // Cemu GX2InitColorControlReg layout
            state_.cb_color_control = (args[2] != 0 ? 2u : 0u) |
                                      (args[3] == 0 ? 0x10u : 0u) |
                                      ((args[1] & 0xFFu) << 8) |
                                      ((args[0] & 0xFFu) << 16);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetBlendControl",
        [this](CPUContext& cpu, GuestMemory&) {
            const auto args = integer_arguments<8>(cpu, memory_);
            if (args[0] >= state_.blend_controls.size()) {
                throw GuestFault("invalid GX2 render target", args[0], 4,
                                 cpu.pc, MemoryAccess::read);
            }
            state_.blend_controls[args[0]] = {true, args};
            // Cemu GX2InitBlendControlReg layout
            const uint32_t word =
                (args[1] & 0x1Fu) | ((args[3] & 7u) << 5) |
                ((args[2] & 0x1Fu) << 8) | ((args[5] & 0x1Fu) << 16) |
                ((args[7] & 7u) << 21) | ((args[6] & 0x1Fu) << 24) |
                ((args[4] != 0 ? 1u : 0u) << 29);
            if (args[0] == 0) {
                state_.cb_blend0_control = word;
            }
            state_.cb_blend_words[args[0]] = word;
            state_.cb_blend_set |= static_cast<uint8_t>(1u << args[0]);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2InitDepthBufferRegs",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t address = cpu.gpr[3];
            memory_.validate_range(address, kDepthBufferSize, cpu.pc,
                                   MemoryAccess::write);
            const LatteSurfaceDescriptor surface{
                read_be32(memory_, address + 0x00, cpu.pc),
                read_be32(memory_, address + 0x04, cpu.pc),
                read_be32(memory_, address + 0x08, cpu.pc),
                read_be32(memory_, address + 0x0C, cpu.pc),
                read_be32(memory_, address + 0x10, cpu.pc),
                read_be32(memory_, address + 0x14, cpu.pc),
                read_be32(memory_, address + 0x18, cpu.pc),
                read_be32(memory_, address + 0x1C, cpu.pc),
                read_be32(memory_, address + 0x30, cpu.pc),
                read_be32(memory_, address + 0x34, cpu.pc)};
            const uint32_t view_mip =
                read_be32(memory_, address + 0x74, cpu.pc);
            const uint32_t first_slice =
                read_be32(memory_, address + 0x78, cpu.pc);
            const uint32_t num_slices =
                read_be32(memory_, address + 0x7C, cpu.pc);
            const uint32_t hiz =
                read_be32(memory_, address + 0x80, cpu.pc);
            uint32_t depth_format = 0;
            uint32_t bytes_per_element = 0;
            uint32_t polygon_offset = 0;
            switch (surface.format) {
            case 0x005:
                depth_format = 1;
                bytes_per_element = 2;
                polygon_offset = 0xF0;
                break;
            case 0x011:
                depth_format = 3;
                bytes_per_element = 4;
                polygon_offset = 0xE8;
                break;
            case 0x80E:
                depth_format = 6;
                bytes_per_element = 4;
                polygon_offset = 0x1E9;
                break;
            case 0x811:
                depth_format = 5;
                bytes_per_element = 4;
                polygon_offset = 0x1EC;
                break;
            case 0x81C:
                depth_format = 7;
                bytes_per_element = 8;
                polygon_offset = 0x1E9;
                break;
            }
            uint32_t slices = 1;
            switch (surface.dim) {
            case 0:
            case 1: break;
            case 2:
            case 4:
            case 5: slices = std::max(1u, surface.depth); break;
            case 3: slices = std::max(6u, surface.depth); break;
            default: slices = 0; break;
            }
            if (depth_format == 0 || surface.aa != 0 || view_mip != 0 ||
                num_slices == 0 || slices == 0) {
                throw GuestFault("unsupported GX2 depth buffer layout",
                                 address, kDepthBufferSize, cpu.pc,
                                 MemoryAccess::read);
            }
            const auto result = calculate_surface_size_and_alignment(surface);
            const auto* layout = std::get_if<LatteSurfaceLayout>(&result);
            if (layout == nullptr || layout->pitch < 8 ||
                (layout->pitch & 7u) != 0) {
                throw GuestFault("unsupported GX2 depth buffer layout",
                                 address, kDepthBufferSize, cpu.pc,
                                 MemoryAccess::read);
            }
            const uint64_t height_denominator =
                static_cast<uint64_t>(layout->pitch) * slices *
                bytes_per_element;
            if (height_denominator == 0 ||
                layout->image_size % height_denominator != 0) {
                throw GuestFault("unsupported GX2 depth buffer layout",
                                 address, kDepthBufferSize, cpu.pc,
                                 MemoryAccess::read);
            }
            const uint32_t pitch_tiles = layout->pitch / 8u;
            const uint64_t aligned_height =
                layout->image_size / height_denominator;
            const uint64_t slice_tiles =
                static_cast<uint64_t>(layout->pitch) * aligned_height / 64u;
            const uint64_t last_slice =
                static_cast<uint64_t>(first_slice) + num_slices - 1u;
            if (pitch_tiles > 0x400 || slice_tiles == 0 ||
                slice_tiles > 0x100000 || last_slice > 0x7FF) {
                throw GuestFault("GX2 depth buffer register overflow",
                                 address, kDepthBufferSize, cpu.pc,
                                 MemoryAccess::read);
            }
            const uint32_t size = (pitch_tiles - 1u) |
                                  (static_cast<uint32_t>(slice_tiles - 1u)
                                   << 10);
            const uint32_t view =
                first_slice | (static_cast<uint32_t>(last_slice) << 13);
            const uint32_t info =
                depth_format | (1u << 3) |
                ((layout->tile_mode & 0xFu) << 15) |
                ((hiz != 0) << 25);
            const uint32_t prefetch =
                ((surface.height / 8u) - 1u) & 0x3FFu;
            const uint32_t preload =
                ((surface.width / 32u) & 0xFFu) << 16 |
                ((surface.height / 32u) & 0xFFu) << 24;
            write_be32(memory_, address + 0x90, size, cpu.pc);
            write_be32(memory_, address + 0x94, view, cpu.pc);
            write_be32(memory_, address + 0x98, info, cpu.pc);
            write_be32(memory_, address + 0x9C, 0xB, cpu.pc);
            write_be32(memory_, address + 0xA0, prefetch, cpu.pc);
            write_be32(memory_, address + 0xA4, preload, cpu.pc);
            write_be32(memory_, address + 0xA8, polygon_offset, cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetDepthBuffer",
        [this](CPUContext& cpu, GuestMemory&) {
            memory_.validate_range(cpu.gpr[3], kDepthBufferSize, cpu.pc,
                                   MemoryAccess::read);
            state_.depth_buffer_address = cpu.gpr[3];
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2ClearColor",
        [this](CPUContext& cpu, GuestMemory&) {
            memory_.validate_range(cpu.gpr[3], kColorBufferSize, cpu.pc,
                                   MemoryAccess::read);
            const auto color = float_arguments<4>(cpu);
            if (!surface_op({Gx2SurfaceOp::Kind::clear, cpu.gpr[3], 0, 0, 0,
                             color, cpu.pc})) {
                clear_color_surface(memory_, cpu.gpr[3], color, cpu.pc);
            }
            state_.last_color_clear =
                {true, {cpu.gpr[3], color[0], color[1], color[2], color[3]}};
            ++state_.color_clear_count;
            notify(Gx2Event::clear_color);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2ClearBuffersEx",
        [this](CPUContext& cpu, GuestMemory&) {
            memory_.validate_range(cpu.gpr[3], kColorBufferSize, cpu.pc,
                                   MemoryAccess::read);
            memory_.validate_range(cpu.gpr[4], kDepthBufferSize, cpu.pc,
                                   MemoryAccess::read);
            const auto values = float_arguments<5>(cpu);
            if (!surface_op({Gx2SurfaceOp::Kind::clear, cpu.gpr[3], 0, 0, 0,
                             {values[0], values[1], values[2], values[3]},
                             cpu.pc})) {
                clear_color_surface(
                    memory_, cpu.gpr[3],
                    {values[0], values[1], values[2], values[3]}, cpu.pc);
            }
            state_.last_color_clear =
                {true,
                 {cpu.gpr[3], values[0], values[1], values[2], values[3]}};
            ++state_.color_clear_count;
            notify(Gx2Event::clear_color);
            state_.last_depth_stencil_clear =
                {true, {cpu.gpr[4], values[4], cpu.gpr[5] & 0xFFu,
                        cpu.gpr[6]}};
            ++state_.depth_stencil_clear_count;
            notify(Gx2Event::clear_depth_stencil);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2ClearDepthStencilEx",
        [this](CPUContext& cpu, GuestMemory&) {
            memory_.validate_range(cpu.gpr[3], kDepthBufferSize, cpu.pc,
                                   MemoryAccess::read);
            state_.last_depth_stencil_clear =
                {true, {cpu.gpr[3], float_arguments<1>(cpu)[0],
                        cpu.gpr[4] & 0xFFu, cpu.gpr[5]}};
            ++state_.depth_stencil_clear_count;
            notify(Gx2Event::clear_depth_stencil);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetClearDepthStencil",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t address = cpu.gpr[3];
            memory_.validate_range(address, kDepthBufferSize, cpu.pc,
                                   MemoryAccess::write);
            write_be32(memory_, address + 0x88,
                       float_arguments<1>(cpu)[0], cpu.pc);
            write_be32(memory_, address + 0x8C, cpu.gpr[4] & 0xFFu, cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2InitColorBufferRegs",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t address = cpu.gpr[3];
            memory_.validate_range(address, kColorBufferSize, cpu.pc,
                                   MemoryAccess::write);
            const LatteSurfaceDescriptor surface{
                read_be32(memory_, address + 0x00, cpu.pc),
                read_be32(memory_, address + 0x04, cpu.pc),
                read_be32(memory_, address + 0x08, cpu.pc),
                read_be32(memory_, address + 0x0C, cpu.pc),
                read_be32(memory_, address + 0x10, cpu.pc),
                read_be32(memory_, address + 0x14, cpu.pc),
                read_be32(memory_, address + 0x18, cpu.pc),
                read_be32(memory_, address + 0x1C, cpu.pc),
                read_be32(memory_, address + 0x30, cpu.pc),
                read_be32(memory_, address + 0x34, cpu.pc)};
            const uint32_t view_mip =
                read_be32(memory_, address + 0x74, cpu.pc);
            const uint32_t first_slice =
                read_be32(memory_, address + 0x78, cpu.pc);
            const uint32_t num_slices =
                read_be32(memory_, address + 0x7C, cpu.pc);
            auto format = color_format(surface.format);
            uint32_t number_type = 0;
            switch (surface.format >> 8) {
            case 0: number_type = 0; break;
            case 1: number_type = 4; break;
            case 2: number_type = 1; break;
            case 3: number_type = 5; break;
            case 4: number_type = 6; break;
            case 8: number_type = 7; break;
            default: format.reset(); break;
            }
            uint32_t slices = 1;
            switch (surface.dim) {
            case 0:
            case 1: break;
            case 2:
            case 4:
            case 5: slices = std::max(1u, surface.depth); break;
            case 3: slices = std::max(6u, surface.depth); break;
            default: slices = 0; break;
            }
            if (!format || surface.aa != 0 ||
                view_mip >= std::max(surface.mip_levels, 1u) ||
                num_slices == 0 || slices == 0) {
                throw GuestFault("unsupported GX2 color buffer layout",
                                 address, kColorBufferSize, cpu.pc,
                                 MemoryAccess::read);
            }
            auto level_surface = surface;
            if (view_mip != 0) {
                level_surface.width =
                    std::max(1u, surface.width >> view_mip);
                if (surface.dim != 0 && surface.dim != 4) {
                    level_surface.height =
                        std::max(1u, surface.height >> view_mip);
                }
                if (surface.dim == 2) {
                    level_surface.depth =
                        std::max(1u, surface.depth >> view_mip);
                }
                level_surface.mip_levels = 1;
                if (surface.tile_mode >= 4 && surface.tile_mode != 16) {
                    level_surface.tile_mode = 0;
                }
            }
            const auto result =
                calculate_surface_size_and_alignment(level_surface);
            const auto* layout = std::get_if<LatteSurfaceLayout>(&result);
            if (layout == nullptr || layout->pitch < 8 ||
                (layout->pitch & 7u) != 0) {
                throw GuestFault("unsupported GX2 color buffer layout",
                                 address, kColorBufferSize, cpu.pc,
                                 MemoryAccess::read);
            }
            const uint64_t height_denominator =
                static_cast<uint64_t>(layout->pitch) * slices *
                format->bytes_per_element;
            if (height_denominator == 0 ||
                layout->image_size % height_denominator != 0) {
                throw GuestFault("unsupported GX2 color buffer layout",
                                 address, kColorBufferSize, cpu.pc,
                                 MemoryAccess::read);
            }
            const uint32_t pitch_tiles = layout->pitch / 8u;
            const uint64_t aligned_height =
                layout->image_size / height_denominator;
            const uint64_t slice_tiles =
                static_cast<uint64_t>(layout->pitch) * aligned_height / 64u;
            const uint64_t last_slice =
                static_cast<uint64_t>(first_slice) + num_slices - 1u;
            if (pitch_tiles > 0x400 || slice_tiles == 0 ||
                slice_tiles > 0x100000 || last_slice > 0x7FF) {
                throw GuestFault("GX2 color buffer register overflow",
                                 address, kColorBufferSize, cpu.pc,
                                 MemoryAccess::read);
            }
            const uint32_t size = (pitch_tiles - 1u) |
                                  (static_cast<uint32_t>(slice_tiles - 1u)
                                   << 10);
            const uint32_t component_swap =
                format->register_format == 12 ||
                        format->register_format == 27
                    ? 2
                    : 0;
            const uint32_t format_type = surface.format >> 8;
            const uint32_t blend_bypass =
                format_type == 1 || surface.format == 0x11 ||
                        surface.format == 0x811 ||
                        surface.format == 0x81C
                    ? 1
                    : 0;
            const uint32_t source_format =
                format_type == 1 ? 1 : format->source_format;
            const uint32_t info =
                (format->register_format << 2) |
                ((layout->tile_mode & 0xFu) << 8) |
                (number_type << 12) | (component_swap << 16) |
                (blend_bypass << 22) | ((format_type == 8) << 25) |
                (source_format << 27);
            const uint32_t view =
                layout->tile_mode == 16
                    ? 0
                    : first_slice |
                          (static_cast<uint32_t>(last_slice) << 13);
            write_be32(memory_, address + 0x88, size, cpu.pc);
            write_be32(memory_, address + 0x8C, info, cpu.pc);
            write_be32(memory_, address + 0x90, view, cpu.pc);
            write_be32(memory_, address + 0x94, 0, cpu.pc);
            return HleAction::return_to_lr;
        });
    const auto set_color_buffer =
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t address = cpu.gpr[3];
            const uint32_t target = cpu.gpr[4];
            if (target >= state_.color_buffers.size()) {
                throw GuestFault("invalid GX2 render target", target, 4,
                                 cpu.pc, MemoryAccess::read);
            }
            memory_.validate_range(address, kColorBufferSize, cpu.pc,
                                   MemoryAccess::read);
            state_.color_buffers[target] = {true, {address, target}};
            return HleAction::return_to_lr;
        };
    runtime.register_handler(
        "gx2", "GX2SetColorBufferRegs", set_color_buffer);
    runtime.register_handler(
        "gx2", "GX2SetColorBuffer", set_color_buffer);
    runtime.register_handler(
        "gx2", "GX2SetBlendConstantColor",
        [this](CPUContext& cpu, GuestMemory&) {
            const auto args = float_arguments<4>(cpu);
            state_.blend_constant = {true, args};
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetViewport",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.viewport = {true, float_arguments<6>(cpu)};
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetScissor",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.scissor = {true, integer_arguments<4>(cpu, memory_)};
            return HleAction::return_to_lr;
        });
    // GX2SetRasterizerClipControl(rasterizerEnable, zClipEnable) keeps
    // half-Z off; ...Ex(rasterizerEnable, zClipEnable, halfZClip) sets it.
    runtime.register_handler(
        "gx2", "GX2SetRasterizerClipControl",
        [this](CPUContext&, GuestMemory&) {
            state_.clip_half_z = false;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetRasterizerClipControlEx",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.clip_half_z = (cpu.gpr[5] & 1u) != 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetAlphaTest",
        [this](CPUContext& cpu, GuestMemory&) {
            const auto reference = float_arguments<1>(cpu);
            state_.alpha_test =
                {true, {cpu.gpr[3], cpu.gpr[4], reference[0]}};
            if (alpha_log_window(state_.draw_count))
                std::fprintf(stderr, "ALPHA-SET GX2SetAlphaTest en=%u func=%u draws=%llu lr=%08X\n",
                             cpu.gpr[3], cpu.gpr[4], static_cast<unsigned long long>(state_.draw_count), cpu.lr);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetTargetChannelMasks",
        [this](CPUContext& cpu, GuestMemory&) {
            const auto args = integer_arguments<8>(cpu, memory_);
            state_.target_channel_masks = {true, args};
            {
                uint32_t mask = 0;  // CB_TARGET_MASK, 4 bits per target
                for (uint32_t i = 0; i < 8; ++i) mask |= (args[i] & 0xFu) << (4 * i);
                state_.cb_target_mask = mask;
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetAlphaToMask",
        [this](CPUContext& cpu, GuestMemory&) {
            const auto args = integer_arguments<2>(cpu, memory_);
            state_.alpha_to_mask = {true, args};
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetupContextStateEx",
        [this](CPUContext& cpu, GuestMemory&) {
            const auto address = cpu.gpr[3];
            const auto flags = cpu.gpr[4];
            memory_.validate_range(address, kContextStateSize, cpu.pc,
                                   MemoryAccess::write);

            auto pending = state_;
            apply_default_state(pending);
            pending.context_setup = {true, {address, flags}};

            clear_range(memory_, address, kContextStateSize, cpu.pc);
            write_be32(memory_, address + kContextProfilingOffset,
                       (flags & 1u) != 0, cpu.pc);
            if ((flags & 2u) == 0) {
                write_be16(memory_, address + kContextDisplayListOffset,
                           static_cast<uint16_t>(Gx2Opcode::load_context),
                           cpu.pc);
                write_be16(memory_, address + kContextDisplayListOffset + 2, 1,
                           cpu.pc);
                write_be32(memory_, address + kContextDisplayListOffset + 4,
                           address, cpu.pc);
                write_be32(memory_, address + kContextDisplayListSizeOffset, 8,
                           cpu.pc);
            }
            state_ = pending;
            return HleAction::return_to_lr;
        });
    // Reg variants apply the Latte register word (payload copied for
    // display-list replay, see register_display_list_handler).
    runtime.register_handler(
        "gx2", "GX2SetBlendControlReg",
        [this](CPUContext& cpu, GuestMemory&) {
            if (cpu.gpr[3] != 0) {
                const uint32_t index = memory_.read32(cpu.gpr[3], cpu.pc);
                if (index == 0) {
                    state_.cb_blend0_control =
                        memory_.read32(cpu.gpr[3] + 4, cpu.pc);
                }
                if (index < state_.cb_blend_words.size()) {
                    state_.cb_blend_words[index] =
                        memory_.read32(cpu.gpr[3] + 4, cpu.pc);
                    state_.cb_blend_set |= static_cast<uint8_t>(1u << index);
                }
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetColorControlReg",
        [this](CPUContext& cpu, GuestMemory&) {
            if (cpu.gpr[3] != 0) {
                state_.cb_color_control = memory_.read32(cpu.gpr[3], cpu.pc);
            }
            return HleAction::return_to_lr;
        });
    // internal command used to re-issue blend registers decoded from
    // raw PM4 display lists (r3=blend0, r4=color_control, r5=target_mask,
    // r6=valid bits).
    runtime.register_handler(
        "gx2", "NWIIU_SetLatteBlendRegs",
        [this](CPUContext& cpu, GuestMemory&) {
            if (cpu.gpr[6] & 1u) {
                state_.cb_blend0_control = cpu.gpr[3];
                state_.cb_blend_words[0] = cpu.gpr[3];
                state_.cb_blend_set |= 1u;
            }
            if (cpu.gpr[6] & 2u) state_.cb_color_control = cpu.gpr[4];
            if (cpu.gpr[6] & 4u) state_.cb_target_mask = cpu.gpr[5];
            return HleAction::return_to_lr;
        });
    // internal command: CB_BLENDn_CONTROL (n >= 1) decoded from raw PM4
    // display lists (r3 = target index, r4 = register word); pmfix3.
    runtime.register_handler(
        "gx2", "NWIIU_SetLatteBlendTarget",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t index = cpu.gpr[3];
            if (index < state_.cb_blend_words.size()) {
                state_.cb_blend_words[index] = cpu.gpr[4];
                state_.cb_blend_set |= static_cast<uint8_t>(1u << index);
            }
            return HleAction::return_to_lr;
        });
    // internal command: SX_ALPHA_TEST_CONTROL / SX_ALPHA_REF decoded from raw
    // PM4 display lists (r3=control, r4=ref float bits, r5=valid bits).
    runtime.register_handler(
        "gx2", "NWIIU_SetLatteAlphaTest",
        [this](CPUContext& cpu, GuestMemory&) {
            auto args = state_.alpha_test.args;
            if (cpu.gpr[5] & 1u) {
                args[0] = (cpu.gpr[3] >> 3) & 1u;  // ALPHA_TEST_ENABLE
                args[1] = cpu.gpr[3] & 7u;         // ALPHA_FUNC
            }
            if (cpu.gpr[5] & 2u) args[2] = cpu.gpr[4];
            state_.alpha_test = {true, args};
            if (alpha_log_window(state_.draw_count))
                std::fprintf(stderr, "ALPHA-SET DLreg ctl=%08X valid=%u en=%u func=%u draws=%llu\n",
                             cpu.gpr[3], cpu.gpr[5], args[0], args[1],
                             static_cast<unsigned long long>(state_.draw_count));
            return HleAction::return_to_lr;
        });
    // pmfix F4 (NWIIU_STATE_REGS=1): Latte register words behind a pointer
    // (display-list payload copy on replay). Without the gate they stay the
    // no-ops they always were (registered below).
    runtime.register_handler(
        "gx2", "GX2SetDepthStencilControlReg",
        [this](CPUContext& cpu, GuestMemory&) {
            if (state_regs_on() && cpu.gpr[3] != 0) {
                state_.depth_stencil = {true, decode_depth_stencil_reg(
                                                  memory_.read32(cpu.gpr[3], cpu.pc))};
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetPolygonControlReg",
        [this](CPUContext& cpu, GuestMemory&) {
            if (state_regs_on() && cpu.gpr[3] != 0) {
                state_.polygon_control = {true, decode_polygon_control_reg(
                                                    memory_.read32(cpu.gpr[3], cpu.pc))};
            }
            if (polyofs_log_on() && cpu.gpr[3] != 0) {  // PA_SU_SC_MODE_CNTL bits 11-13
                const uint32_t w = memory_.read32(cpu.gpr[3], cpu.pc);
                polyofs_log("GX2SetPolygonControlReg(offset enables 11-13)",
                            {static_cast<double>((w >> 11) & 1u), static_cast<double>((w >> 12) & 1u),
                             static_cast<double>((w >> 13) & 1u)});
            }
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetAlphaTestReg",
        [this](CPUContext& cpu, GuestMemory&) {
            if (state_regs_on() && cpu.gpr[3] != 0) {
                const auto decoded =
                    decode_alpha_test_reg(memory_.read32(cpu.gpr[3], cpu.pc));
                state_.alpha_test = {
                    true,
                    {decoded.enable, decoded.func,
                     memory_.read32(cpu.gpr[3] + 4, cpu.pc)}};
            }
            if (alpha_log_window(state_.draw_count))
                std::fprintf(stderr, "ALPHA-SET GX2SetAlphaTestReg ptr=%08X word=%08X regs_on=%d draws=%llu\n",
                             cpu.gpr[3], cpu.gpr[3] ? memory_.read32(cpu.gpr[3], cpu.pc) : 0u,
                             state_regs_on() ? 1 : 0, static_cast<unsigned long long>(state_.draw_count));
            return HleAction::return_to_lr;
        });
    // ---- tphd-gx2: the Twilight Princess HD gx2 imports no other title used ----
    // GX2SetClearDepth / GX2SetClearStencil: like GX2SetClearDepthStencil, one
    // field each (Cemu GX2_Blit.cpp; DB_DEPTH_CLEAR / DB_STENCIL_CLEAR only).
    runtime.register_handler(
        "gx2", "GX2SetClearDepth",
        [this](CPUContext& cpu, GuestMemory&) {
            memory_.validate_range(cpu.gpr[3], kDepthBufferSize, cpu.pc, MemoryAccess::write);
            write_be32(memory_, cpu.gpr[3] + 0x88, float_arguments<1>(cpu)[0], cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetClearStencil",
        [this](CPUContext& cpu, GuestMemory&) {
            memory_.validate_range(cpu.gpr[3], kDepthBufferSize, cpu.pc, MemoryAccess::write);
            write_be32(memory_, cpu.gpr[3] + 0x8C, cpu.gpr[4] & 0xFFu, cpu.pc);
            return HleAction::return_to_lr;
        });
    // Cemu GX2_Misc.cpp: the swap interval set last; the GPU timeout is 1000.
    runtime.register_handler(
        "gx2", "GX2GetSwapInterval",
        [this](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = state_.swap_interval;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2GetGPUTimeout",
        [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 0x3E8;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2SetTVGamma",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.tv_gamma = {true, {float_arguments<1>(cpu)[0], 0}};
            return HleAction::return_to_lr;
        });
    // MSAA is not modelled by the renderer (surfaces with aa != 0 are refused):
    // the mode is kept for diagnostics only.
    runtime.register_handler(
        "gx2", "GX2SetAAMode",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.aa_mode = cpu.gpr[3];
            return HleAction::return_to_lr;
        });
    // Decaf gx2_misc.cpp: params 0 hang state (read only), 1 hang response,
    // 2 hang-reset swap timeout, 3 hang-reset swaps out of sync; Set returns
    // TRUE for 1..3 (response <= 2), Get returns the value or -1.
    runtime.register_handler(
        "gx2", "GX2SetMiscParam",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t param = cpu.gpr[3], value = cpu.gpr[4];
            const bool ok = param >= 1 && param <= 3 && (param != 1 || value <= 2);
            if (ok) state_.misc_params[param] = value;
            cpu.gpr[3] = ok ? 1 : 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2GetMiscParam",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t param = cpu.gpr[3];
            cpu.gpr[3] = param <= 3 ? state_.misc_params[param] : 0xFFFFFFFFu;
            return HleAction::return_to_lr;
        });
    // Debug / resource-tracking entry points: nothing tracked, nothing printed.
    for (const char* symbol : {"GX2PrintGPUStatus", "GX2TempDumpResources", "GX2SetHiStencilInfo"}) {
        runtime.register_handler(
            "gx2", symbol, [](CPUContext&, GuestMemory&) { return HleAction::return_to_lr; });
    }
    runtime.register_handler(
        "gx2", "GX2TempGetResourceCount",
        [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2RGetDebugOptions",
        [](CPUContext& cpu, GuestMemory&) {
            cpu.gpr[3] = 0;
            return HleAction::return_to_lr;
        });
    // Cemu GX2_Resource.cpp: the allocator pair is stored; no GX2R buffer API
    // is bound, so nothing calls it yet.
    runtime.register_handler(
        "gx2", "GX2RSetAllocator",
        [this](CPUContext& cpu, GuestMemory&) {
            state_.gx2r_allocator = {true, {cpu.gpr[3], cpu.gpr[4]}};
            return HleAction::return_to_lr;
        });
    // GX2CopySurfaceEx shares r3..r8 with GX2CopySurface. A single rectangle
    // covering both surfaces at origin can use the whole-surface path. A
    // partial or offset copy requires a separate path to preserve other texels.
    runtime.register_handler(
        "gx2", "GX2CopySurfaceEx",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t count = cpu.gpr[9], rects = cpu.gpr[10];
            bool full = false;
            if (count == 1 && rects != 0) {
                const uint32_t points = integer_arguments<9>(cpu, memory_)[8];
                if (points != 0) {
                    const auto extent = [&](uint32_t surface, uint32_t level) {
                        memory_.validate_range(surface, kCopySurfaceDescriptorSize, cpu.pc,
                                               MemoryAccess::read);
                        const uint32_t shift = std::min(level, 31u);
                        return std::array{
                            std::max(1u, read_be32(memory_, surface + 0x04, cpu.pc) >> shift),
                            std::max(1u, read_be32(memory_, surface + 0x08, cpu.pc) >> shift),
                        };
                    };
                    const auto source = extent(cpu.gpr[3], cpu.gpr[4]);
                    const auto destination = extent(cpu.gpr[6], cpu.gpr[7]);
                    memory_.validate_range(rects, 16, cpu.pc, MemoryAccess::read);
                    memory_.validate_range(points, 8, cpu.pc, MemoryAccess::read);
                    full = source == destination &&
                           read_be32(memory_, points, cpu.pc) == 0 &&
                           read_be32(memory_, points + 4, cpu.pc) == 0 &&
                           read_be32(memory_, rects, cpu.pc) == 0 &&
                           read_be32(memory_, rects + 4, cpu.pc) == 0 &&
                           read_be32(memory_, rects + 8, cpu.pc) == source[0] &&
                           read_be32(memory_, rects + 12, cpu.pc) == source[1];
                }
            }
            if (!full) {
                static std::atomic<uint32_t> logged{0};
                if (logged.fetch_add(1, std::memory_order_relaxed) < 8) {
                    std::fprintf(stderr,
                                 "GX2-COPYSURFACEEX skipped: %u rect(s) outside whole-surface support "
                                 "src=%08X dst=%08X pc=%08X\n",
                                 count, cpu.gpr[3], cpu.gpr[6], cpu.pc);
                }
                return HleAction::return_to_lr;
            }
            if (surface_op({Gx2SurfaceOp::Kind::copy, cpu.gpr[3], cpu.gpr[6], 0,
                            cpu.gpr[4] | cpu.gpr[5] | cpu.gpr[7] | cpu.gpr[8],
                            {cpu.gpr[4], cpu.gpr[5], cpu.gpr[7], cpu.gpr[8]}, cpu.pc})) {
                return HleAction::return_to_lr;
            }
            flush_lazy_scan_all();
            copy_surface(memory_, cpu);
            return HleAction::return_to_lr;
        });
    // GX2AllocateTilingApertureEx(surface, level, slice, endian, *handle,
    // *address) / GX2FreeTilingAperture(handle), Cemu GX2_TilingAperture.cpp:
    // the level is detiled into a linear window (row stride = level pitch) at
    // 0xE8000000 (32 MB, the DC-invalid range); free writes it back tiled when
    // the CPU changed it (a read-only peek, e.g. a depth readout, leaves the
    // surface untouched, like Cemu's write-skip). Up to 32 apertures. A layout
    // the runtime cannot tile still gets a zeroed window (never written back),
    // so the caller never dereferences a missing address. The window holds the
    // guest-memory bytes: a GPU-resident target is as fresh as its last
    // readback (NWIIU_RT_READBACK).
    runtime.register_handler(
        "gx2", "GX2AllocateTilingApertureEx",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t surface = cpu.gpr[3], level = cpu.gpr[4], slice = cpu.gpr[5];
            const uint32_t handle_out = cpu.gpr[7], address_out = cpu.gpr[8];
            const auto geometry = aperture_geometry(memory_, surface, level, slice, cpu.pc);
            uint32_t size = 0;
            if (geometry) {
                size = geometry->pitch * geometry->height * geometry->bytes_per_element;
            } else {
                size = std::max<uint32_t>(read_be32(memory_, surface + 0x20, cpu.pc), 0x1000);
                static std::atomic<uint32_t> logged{0};
                if (logged.fetch_add(1, std::memory_order_relaxed) < 8) {
                    std::fprintf(stderr,
                                 "GX2-APERTURE unsupported layout surface=%08X level=%u slice=%u "
                                 "mode=%u format=%X: zeroed window\n",
                                 surface, level, slice, read_be32(memory_, surface + 0x30, cpu.pc),
                                 read_be32(memory_, surface + 0x14, cpu.pc));
                }
            }
            size = (size + 0xFFFu) & ~0xFFFu;
            // first fit, 4 KB aligned, among the live windows
            uint32_t slot = 32, offset = 0;
            for (uint32_t i = 0; i < apertures_.size() && slot == 32; ++i) {
                if (!apertures_[i].used) slot = i;
            }
            bool placed = false;
            while (slot != 32 && !placed && uint64_t{offset} + size <= kTilingApertureSize) {
                placed = true;
                for (const auto& a : apertures_) {
                    if (!a.used) continue;
                    const uint32_t start = a.address - kTilingApertureBase;
                    if (offset < start + a.size && start < offset + size) {
                        offset = (start + a.size + 0xFFFu) & ~0xFFFu;
                        placed = false;
                    }
                }
            }
            if (slot == 32 || !placed || size == 0) {
                std::fprintf(stderr, "GX2-APERTURE exhausted (32 windows / 32 MB) size=%u\n", size);
                if (handle_out != 0) write_be32(memory_, handle_out, 0xFFFFFFFFu, cpu.pc);
                if (address_out != 0) write_be32(memory_, address_out, 0, cpu.pc);
                return HleAction::return_to_lr;
            }
            try {
                memory_.validate_range(kTilingApertureBase, kTilingApertureSize, cpu.pc,
                                       MemoryAccess::write);
            } catch (const GuestFault&) {
                memory_.map(kTilingApertureBase, kTilingApertureSize, {true, true, false});
            }
            auto& a = apertures_[slot];
            a = {};
            a.used = true;
            a.address = kTilingApertureBase + offset;
            a.size = size;
            std::vector<uint8_t> linear(size, 0);
            if (geometry) {
                flush_lazy_scan_all();
                a.image = geometry->image;
                a.image_size = geometry->image_size;
                a.pitch = geometry->pitch;
                a.width = geometry->width;
                a.height = geometry->height;
                a.mode = geometry->mode;
                a.swizzle = geometry->swizzle;
                a.bytes_per_element = geometry->bytes_per_element;
                std::vector<uint8_t> tiled(geometry->image_size);
                memory_.read_bytes(geometry->image, tiled, cpu.pc);
                static const bool fast =
                    aperture::fast_enabled(NWII_CACHED_GETENV("NWIIU_APERTURE_FAST"));
                if (fast) {
                    const ApertureGeometry& g = *geometry;
                    aperture_detiler_.run(
                        {g.image, g.image_size, g.pitch, g.width, g.height, g.mode,
                         g.swizzle, g.bytes_per_element},
                        tiled, linear, [&g](uint32_t x, uint32_t y) {
                            return uint64_t{surface_pixel_offset(
                                x, y, g.pitch, g.mode, g.swizzle, g.bytes_per_element)};
                        });
                    const auto& st = aperture_detiler_.stats();
                    if (st.calls == 1 || st.calls - aperture_stats_logged_ >= 600) {
                        aperture_stats_logged_ = st.calls;
                        std::fprintf(stderr,
                                     "GX2-APERTURE-FAST calls=%llu reused=%llu planned=%llu "
                                     "plans=%llu last=%08X %ux%u pitch=%u mode=%u swz=%X "
                                     "bpe=%u (NWIIU_APERTURE_FAST=1)\n",
                                     static_cast<unsigned long long>(st.calls),
                                     static_cast<unsigned long long>(st.reused),
                                     static_cast<unsigned long long>(st.planned),
                                     static_cast<unsigned long long>(st.plans_built),
                                     st.last.image, st.last.width, st.last.height,
                                     st.last.pitch, st.last.mode, st.last.swizzle,
                                     st.last.bytes_per_element);
                    }
                } else {
                    aperture_copy(*geometry, tiled, linear, true);
                }
            }
            memory_.write_bytes(a.address, linear, cpu.pc);
            a.handed_out = std::move(linear);
            if (handle_out != 0) write_be32(memory_, handle_out, slot, cpu.pc);
            if (address_out != 0) write_be32(memory_, address_out, a.address, cpu.pc);
            return HleAction::return_to_lr;
        });
    runtime.register_handler(
        "gx2", "GX2FreeTilingAperture",
        [this](CPUContext& cpu, GuestMemory&) {
            const uint32_t handle = cpu.gpr[3];
            if (handle >= apertures_.size() || !apertures_[handle].used) {
                return HleAction::return_to_lr;  // Cemu: "invalid handle", ignored
            }
            auto& a = apertures_[handle];
            if (a.image != 0) {
                std::vector<uint8_t> linear(a.size);
                memory_.read_bytes(a.address, linear, cpu.pc);
                if (linear != a.handed_out) {
                    const ApertureGeometry g{a.image, a.image_size, a.pitch, a.width, a.height,
                                             a.mode, a.swizzle, a.bytes_per_element};
                    std::vector<uint8_t> tiled(a.image_size);
                    memory_.read_bytes(a.image, tiled, cpu.pc);
                    aperture_copy(g, tiled, linear, false);
                    flush_lazy_scan_all();
                    memory_.write_bytes(a.image, tiled, cpu.pc);
                }
            }
            a = {};
            return HleAction::return_to_lr;
        });
    for (const char* symbol :
         {"GX2SetBlendConstantColorReg", "GX2SetGeometrySampler",
          "GX2SetGeometrySamplerBorderColor", "GX2SetGeometryShader",
          "GX2SetGeometryShaderInputRingBuffer",
          "GX2SetGeometryShaderOutputRingBuffer", "GX2SetGeometryTexture",
          "GX2SetLineWidth", "GX2SetPixelSamplerBorderColor",
          "GX2SetPointSize",
          "GX2SetVertexSampler",
          "GX2SetVertexSamplerBorderColor"}) {
        runtime.register_handler(
            "gx2", symbol,
            [](CPUContext&, GuestMemory&) {
                return HleAction::return_to_lr;
            });
    }
}
} // namespace nwii::runtime

namespace nwii::runtime {

// NWIIU_SWAP_PACE=1 enables wall-clock vblank pacing (default off);
// NWIIU_SWAP_PACE=0 (or unset) leaves swaps uncapped for benchmarking.
// NWIIU_FPS_CAP=<n> additionally hard-caps the flip rate to n per second.
SwapPacer* Gx2Runtime::resolve_pacer() {
    if (!pacer_resolved_ &&
        pace_deferred_for_skip(state_.swap_count, NWII_CACHED_GETENV("NWIIU_GPU_SKIP_TO_SWAP"),
                               NWII_CACHED_GETENV("NWIIU_SKIP_UNPACED"))) {
        return nullptr;  // resolved (pacer + clock tie) once the skip ends
    }
    if (!pacer_resolved_) {
        pacer_resolved_ = true;
        const char* on = NWII_CACHED_GETENV("NWIIU_SWAP_PACE");
        if (on != nullptr && on[0] == '1') {
            double cap = 0.0;
            if (const char* c = NWII_CACHED_GETENV("NWIIU_FPS_CAP")) {
                cap = std::atof(c);
            }
            using clock = std::chrono::steady_clock;
            pacer_ = std::make_unique<SwapPacer>(
                [] {
                    return static_cast<int64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            clock::now().time_since_epoch())
                            .count());
                },
                [this](int64_t when) {
                    // Diagnostic control: pacing while holding the HLE gate
                    // prevents movie/audio workers on other cores using HLE.
                    // Keep the vblank deadline and swap policy unchanged.
                    if (NWII_CACHED_GETENV("NWIIU_PACER_UNLOCK_HLE") != nullptr &&
                        machine_ != nullptr) {
                        machine_->sleep_host_until(when);
                    } else {
                        std::this_thread::sleep_until(
                            clock::time_point(std::chrono::nanoseconds(when)));
                    }
                },
                SwapPacer::kNtscVblankNs, cap);
            pacer_->set_vsync_grace_ns(
                parse_vsync_grace_ns(NWII_CACHED_GETENV("NWIIU_VSYNC_GRACE_US")));
            // NWIIU_SWAP_PACE_CLOCK=0 (debug): pace without the clock tie.
            const char* ck = NWII_CACHED_GETENV("NWIIU_SWAP_PACE_CLOCK");
            if (ck == nullptr || ck[0] != '0')
            clock_tie_ = std::make_unique<GuestClockTie>(
                [] {
                    return static_cast<int64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            clock::now().time_since_epoch())
                            .count());
                },
                [](int64_t when) {
                    std::this_thread::sleep_until(
                        clock::time_point(std::chrono::nanoseconds(when)));
                });
        }
        attach_clock_tie();
    }
    return pacer_.get();
}

void Gx2Runtime::attach_clock_tie() {
    if (clock_tie_ != nullptr && machine_ != nullptr) {
        clock_tie_->start(machine_->current_time_ticks());
        machine_->set_clock_tie(clock_tie_.get());
    }
}

// NWIIU_SWAP_PACE_STATS=1: once per wall second, flips/s and how fast the
// guest clock ran against wall time (1.0 = guest timebase equals wall).
void Gx2Runtime::pace_stats(uint64_t flips) {
    if (NWII_CACHED_GETENV("NWIIU_SWAP_PACE_STATS") == nullptr) {
        return;
    }
    const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    // Flip-to-flip wall interval histogram (ms): <20 / 20-28 / 28-38 / 38-52 /
    // >=52. At interval 2 nearly everything must land in 28-38; a short
    // bucket would be a 2-frame burst.
    if (pace_last_flip_wall_ != 0) {
        const double ms = static_cast<double>(now - pace_last_flip_wall_) / 1e6;
        ++pace_hist_[ms < 20 ? 0 : ms < 28 ? 1 : ms < 38 ? 2 : ms < 52 ? 3 : 4];
    }
    pace_last_flip_wall_ = now;
    if (pace_stat_wall_ == 0) {
        pace_stat_wall_ = now;
        pace_stat_flips_ = flips;
        pace_stat_ticks_ = machine_ ? machine_->current_time_ticks() : 0;
        return;
    }
    if (now - pace_stat_wall_ < 1000000000LL) {
        return;
    }
    const uint64_t ticks = machine_ ? machine_->current_time_ticks() : 0;
    const double wall = static_cast<double>(now - pace_stat_wall_) / 1e9;
    std::fprintf(stderr,
                 "PACE-STATS flips/s=%.2f vsync_waits/s=%.2f interval=%u "
                 "guest_time_ratio=%.3f os_time_reads/s=%.0f pace_sleep_ms/flip=%.2f "
                 "idle_sleep_ms/flip=%.2f hist[<20,20-28,28-38,38-52,>=52]=%llu,%llu,%llu,%llu,%llu swap_blocks=%llu grace_hits=%llu\n",
                 static_cast<double>(flips - pace_stat_flips_) / wall,
                 static_cast<double>(state_.vsync_wait_count -
                                     pace_stat_vsyncs_) / wall,
                 state_.swap_interval,
                 static_cast<double>(ticks - pace_stat_ticks_) /
                     (wall * (abi::kBusClockSpeed / 4.0)),
                 static_cast<double>(g_os_time_reads.load() -
                                     pace_stat_reads_) / wall,
                 (pace_sleep_ns_ - pace_stat_sleep_) / 1e6 /
                     std::max<double>(1.0, flips - pace_stat_flips_),
                 ((clock_tie_ ? clock_tie_->idle_sleep_ns() : 0) -
                  pace_stat_idle_) / 1e6 /
                     std::max<double>(1.0, flips - pace_stat_flips_),
                 static_cast<unsigned long long>(pace_hist_[0]),
                 static_cast<unsigned long long>(pace_hist_[1]),
                 static_cast<unsigned long long>(pace_hist_[2]),
                 static_cast<unsigned long long>(pace_hist_[3]),
                 static_cast<unsigned long long>(pace_hist_[4]),
                 static_cast<unsigned long long>(pace_swap_blocks_),
                 static_cast<unsigned long long>(pacer_ ? pacer_->grace_hits() : 0));
    pace_hist_.fill(0);
    pace_stat_sleep_ = pace_sleep_ns_;
    pace_stat_idle_ = clock_tie_ ? clock_tie_->idle_sleep_ns() : 0;
    pace_stat_reads_ = g_os_time_reads.load();
    pace_stat_wall_ = now;
    pace_stat_flips_ = flips;
    pace_stat_vsyncs_ = state_.vsync_wait_count;
    pace_stat_ticks_ = ticks;
}

} // namespace nwii::runtime

// pmload NWIIU_PROFILE=<name>: export the game's recommended gate set before
// any gate is read (this TU is always linked into a game binary).
namespace {
__attribute__((constructor)) void nwiiu_apply_env_profile() {
    g_dl_arena_env_preset = std::getenv("NWIIU_DL_ARENA_FAST") != nullptr;
    const char* profile = std::getenv("NWIIU_PROFILE");
    const size_t set = nwii::runtime::envprofile::apply(
        profile, [](const char* k) { return std::getenv(k); },
        [](const char* k, const char* v) { setenv(k, v, 0); });
    if (profile != nullptr && profile[0] != '\0') {
        // wiiusplit: which table the profile came from (built in / title config),
        // so a run log proves the rows were applied (title profiles need
        // NWIIU_TITLE_CONFIG).
        std::fprintf(stderr, "ENV-PROFILE name=%s source=%s set=%zu\n", profile,
                     nwii::runtime::envprofile::describe(profile).c_str(), set);
    }
    // csshaderlist S1: the profile's [shader_list] (NWIIU_SHADER_LIST=1).
    nwii::runtime::titlecfg::apply_env();
}
}  // namespace
