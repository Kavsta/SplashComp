#include <atomic>
#include "runtime/env_cache.h"
#include "runtime/env_parse.h"
#include "runtime/latte_shader.h"
#include "runtime/gx2_raster_state.h"

#include <shaderc/shaderc.hpp>

#include <algorithm>
#include <cctype>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <cstdint>
#include <iomanip>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nwii::runtime {
namespace {
constexpr std::array<const char*, 4> kChannel{"x", "y", "z", "w"};

uint32_t word(std::span<const uint8_t> bytes, size_t offset,
              const char* stage) {
    if (offset > bytes.size() || bytes.size() - offset < 4) {
        throw std::runtime_error(std::string{"truncated Latte "} + stage +
                                 " shader at byte " +
                                 std::to_string(offset));
    }
    return static_cast<uint32_t>(bytes[offset]) |
           (static_cast<uint32_t>(bytes[offset + 1]) << 8) |
           (static_cast<uint32_t>(bytes[offset + 2]) << 16) |
           (static_cast<uint32_t>(bytes[offset + 3]) << 24);
}

std::string unsupported(const char* stage, size_t offset, uint32_t first,
                        uint32_t second) {
    std::ostringstream message;
    message << "unsupported Latte " << stage << " instruction at byte 0x"
            << std::hex << offset << " raw=0x" << std::setw(8)
            << std::setfill('0') << first << ":0x" << std::setw(8) << second;
    return message.str();
}

uint32_t components(uint32_t format) {
    switch (format) {
    case 1:
    case 5:
    case 6:
    case 13:
    case 14: return 1;
    case 2:
    case 7:
    case 15:
    case 16:
    case 29:
    case 30: return 2;
    case 22:
    case 47:
    case 48: return 3;
    case 25:
    case 26:
    case 27:
    case 31:
    case 32: return 4;
    case 34:
    case 35: return 4;
    default:
        throw std::runtime_error("unsupported Latte vertex format " +
                                 std::to_string(format));
    }
}

std::string vector_type(uint32_t count) {
    return count == 1 ? "float" : "vec" + std::to_string(count);
}

std::string selected(const std::string& value, uint32_t selection) {
    if (selection < 4) {
        return value + "." + kChannel[selection];
    }
    if (selection == 4 || selection == 7) {
        return "0.0";
    }
    if (selection == 5) {
        return "1.0";
    }
    throw std::runtime_error("unsupported Latte component selection " +
                             std::to_string(selection));
}

std::vector<LatteVertexInput>
parse_fetch(std::span<const uint8_t> program) {
    if (program.size() < 16) {
        throw std::runtime_error("truncated Latte fetch shader");
    }
    const uint32_t address = word(program, 0, "fetch");
    const uint32_t cf = word(program, 4, "fetch");
    // GX2InitFetchShader emits a lone RETURN for a shader with no vertex
    // attributes. Such shaders can generate their vertices from VertexID.
    if (address == 0 && ((cf >> 23) & 0x7Fu) == 0x14u) {
        return {};
    }
    if (((cf >> 23) & 0x7Fu) != 3) {
        throw std::runtime_error(unsupported("fetch CF", 0, address, cf));
    }
    const uint32_t count = ((cf >> 10) & 7u) +
                           (((cf >> 19) & 1u) << 3) + 1;
    std::vector<LatteVertexInput> inputs;
    inputs.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const size_t offset = static_cast<size_t>(address) * 8 + i * 16;
        const uint32_t w0 = word(program, offset, "fetch");
        const uint32_t w1 = word(program, offset + 4, "fetch");
        const uint32_t w2 = word(program, offset + 8, "fetch");
        if ((w0 & 0x1Fu) != 1) {
            throw std::runtime_error(
                unsupported("fetch VTX", offset, w0, w1));
        }
        const uint32_t resource = (w0 >> 8) & 0xFFu;
        if (resource < 0xA0u) {
            throw std::runtime_error("invalid Latte attribute resource");
        }
        inputs.push_back({
            w1 & 0xFFu,
            resource - 0xA0u,
            w2 & 0xFFFFu,
            (w1 >> 22) & 0x3Fu,
            (w1 >> 28) & 3u,
            ((w1 >> 30) & 1u) != 0,
            {(w1 >> 9) & 7u, (w1 >> 12) & 7u, (w1 >> 15) & 7u,
             (w1 >> 18) & 7u},
            (w2 >> 16) & 3u,
        });
        static_cast<void>(components(inputs.back().data_format));
    }
    return inputs;
}

struct AluInstruction {
    uint32_t w0{};
    uint32_t w1{};
};

uint32_t source_count(const AluInstruction& instruction) {
    if (((instruction.w1 >> 15) & 7u) != 0) {
        return 3;
    }
    switch ((instruction.w1 >> 7) & 0x7FFu) {
    case 0x19: return 1;
    case 0x16: return 1;
    case 0x18: return 1;  // MOVA_INT
    case 0x50: return 2;
    default: return 2;
    }
}
bool is_transcendental(uint32_t opcode) {
    return (opcode >= 0x61 && opcode <= 0x6F) || opcode == 0x73 ||
           opcode == 0x74 || opcode == 0x75 || opcode == 0x76 ||
           opcode == 0x79;
}


std::string source(const AluInstruction& instruction, uint32_t index,
                   const std::vector<uint32_t>& literals,
                   const std::array<uint32_t, 2>& kcache,
                   const std::array<uint32_t, 2>& kcache_banks,
                   std::vector<LatteUniformBlockRef>& block_refs) {
    uint32_t selector{};
    uint32_t channel{};
    bool negate{};
    bool absolute{};
    if (index == 0) {
        selector = instruction.w0 & 0x1FFu;
        channel = (instruction.w0 >> 10) & 3u;
        negate = ((instruction.w0 >> 12) & 1u) != 0;
        absolute = ((instruction.w1 >> 15) & 7u) == 0 &&
                   (instruction.w1 & 1u) != 0;
    } else if (index == 1) {
        selector = (instruction.w0 >> 13) & 0x1FFu;
        channel = (instruction.w0 >> 23) & 3u;
        negate = ((instruction.w0 >> 25) & 1u) != 0;
        absolute = ((instruction.w1 >> 15) & 7u) == 0 &&
                   ((instruction.w1 >> 1) & 1u) != 0;
    } else {
        selector = instruction.w1 & 0x1FFu;
        channel = (instruction.w1 >> 10) & 3u;
        negate = ((instruction.w1 >> 12) & 1u) != 0;
    }
    const bool relative = index == 0
                              ? ((instruction.w0 >> 9) & 1u) != 0
                          : index == 1
                              ? ((instruction.w0 >> 22) & 1u) != 0
                              : ((instruction.w1 >> 9) & 1u) != 0;

    std::string value;
    if (selector < 128) {
        value = "R[" + std::to_string(selector) + "]." + kChannel[channel];
    } else if (selector < 192 && relative && latte_kcache_rel_enabled() &&
               ((instruction.w0 >> 26) & 7u) < 4u) {
        // cemu-ref F2 NWIIU_KCACHE_REL: relative kcache read. The locked
        // window (2 lines = 32 vec4 from the kcache base) is appended as one
        // contiguous run of refs and indexed with AR (clamped to the window;
        // Cemu binds the whole buffer, FULL_CBANK).
        constexpr std::array<const char*, 4> kIndexChannel{"x", "y", "z", "w"};
        const uint32_t cache = selector < 160 ? 0 : 1;
        const uint32_t first = static_cast<uint32_t>(block_refs.size());
        for (uint32_t v = 0; v < kLatteKcacheRelWindow; ++v) {
            block_refs.push_back(LatteUniformBlockRef{kcache_banks[cache], kcache[cache] + v});
        }
        const uint32_t offset = selector - (cache == 0 ? 128 : 160);
        value = "b[" + std::to_string(first) + " + clamp(" + std::to_string(offset) +
                " + int(AR." + kIndexChannel[(instruction.w0 >> 26) & 7u] + "), 0, " +
                std::to_string(kLatteKcacheRelWindow - 1) + ")]." + kChannel[channel];
    } else if (selector < 192) {
        const uint32_t cache = selector < 160 ? 0 : 1;
        const LatteUniformBlockRef ref{
            kcache_banks[cache],
            kcache[cache] + selector - (cache == 0 ? 128 : 160)};
        auto found = std::find(block_refs.begin(), block_refs.end(), ref);
        if (found == block_refs.end()) {
            found = block_refs.insert(block_refs.end(), ref);
        }
        value = "b[" +
                std::to_string(
                    static_cast<size_t>(found - block_refs.begin())) +
                "]." + kChannel[channel];
    } else if (selector >= 256) {
        std::string address = std::to_string(selector - 256);
        if (relative) {
            constexpr std::array<const char*, 4> kIndexChannel{
                "x", "y", "z", "w"};
            const uint32_t mode = (instruction.w0 >> 26) & 7u;
            if (mode >= kIndexChannel.size()) {
                throw std::runtime_error(
                    "unsupported Latte relative constant index mode");
            }
            address += " + int(AR." + std::string{kIndexChannel[mode]} + ")";
        }
        value = "c[" + address + "]." + kChannel[channel];
    } else {
        switch (selector) {
        case 248: value = "0.0"; break;
        case 249: value = "1.0"; break;
        case 250: value = "uintBitsToFloat(1u)"; break;
        case 251: value = "uintBitsToFloat(0xFFFFFFFFu)"; break;
        case 252: value = "0.5"; break;
        case 253:
            if (channel >= literals.size()) {
                throw std::runtime_error("missing Latte ALU literal");
            }
            value = "uintBitsToFloat(" + std::to_string(literals[channel]) +
                    "u)";
            break;
        case 254: value = "PV." + std::string{kChannel[channel]}; break;
        case 255: value = "PS"; break;
        default:
            throw std::runtime_error("unsupported Latte ALU source " +
                                     std::to_string(selector));
        }
    }
    if (absolute) {
        value = "abs(" + value + ")";
    }
    if (negate) {
        value = "-(" + value + ")";
    }
    return value;
}

class Emitter {
public:
    Emitter(const char* stage, std::span<const uint8_t> program)
        : stage_(stage), program_(program) {}

    void set_cube_mask(uint32_t mask) { cube_mask_ = mask; }
    // wwhd2: the layer mask word = cube slots (bits 0-15 with NWIIU_TEX_ARRAY,
    // else all bits) + 2D array slots (bits 16-31, NWIIU_TEX_ARRAY only).
    bool slot_cube(uint32_t resource) const {
        return resource < 32 &&
               ((latte_layer_cube_bits(cube_mask_, latte_tex_array_enabled()) >> resource) & 1u) != 0;
    }
    bool slot_array(uint32_t resource) const {
        return resource < 16 &&
               ((latte_layer_array_bits(cube_mask_, latte_tex_array_enabled()) >> resource) & 1u) != 0;
    }

    void set_color_slots(const uint8_t* slots) {
        for (uint32_t i = 0; i < 8; ++i) {
            color_slot_[i] = slots[i];
        }
    }

    void emit(std::ostringstream& output) {
        for (size_t cf_offset = 0; cf_offset + 8 <= program_.size();
             cf_offset += 8) {
            const uint32_t w0 = word(program_, cf_offset, stage_);
            const uint32_t w1 = word(program_, cf_offset + 4, stage_);
            const uint32_t type = (w1 >> 28) & 3u;
            if (type == 2 || type == 3) {
                emit_alu(output, w0, w1);
            } else if (type == 1) {
                emit_export(output, w0, w1);
            } else {
                const uint32_t opcode = (w1 >> 23) & 0x7Fu;
                if (opcode == 0 || opcode == 0x0A || opcode == 0x13 ||
                    opcode == 0x14 || opcode == 0x19) {
                } else if (opcode == 0x0B || opcode == 0x0C) {
                    note_push();
                    output << "  execStack[execStackIndex++] = execActive;\n";
                } else if (opcode == 0x0D) {
                    output << "  if (execStack[execStackIndex - 1]) "
                              "execActive = !execActive;\n";
                } else if (opcode == 0x0E) {
                    note_pop(w1 & 7u);
                    output << "  execStackIndex -= " << (w1 & 7u)
                           << "; execActive = execStack[execStackIndex];\n";
                } else if (opcode == 0x06 || opcode == 0x07) {
                    // LOOP_START_DX10 / NO_AL, as Cemu's legacy
                    // decompiler: loop while the exec mask stays active.
                    output << "  { bool loopActive = execActive; int loopGuard"
                           << cf_offset << " = 0;\n"
                              "  while (execActive && loopGuard" << cf_offset
                           << "++ < 256) {\n";
                } else if (opcode == 0x05) {  // LOOP_END
                    output << "  }\n  execActive = loopActive; }\n";
                } else if (opcode == 0x09) {  // LOOP_BREAK
                    output << "  if (execActive) break;\n";
                } else if (opcode == 1) {
                    emit_texture(output, w0, w1);
                } else {
                    throw std::runtime_error(
                        unsupported(stage_, cf_offset, w0, w1));
                }
            }
            if (((type == 0 || type == 1) && ((w1 >> 21) & 1u) != 0) ||
                (((w1 >> 23) & 0x7Fu) == 0x14 && type == 0)) {
                break;
            }
        }
    }

    const std::vector<uint32_t>& samplers() const { return samplers_; }
    // wwhd3: deepest execStack use of the emitted (structured, linear) code.
    uint32_t max_exec_depth() const { return max_exec_depth_; }
    const std::vector<uint32_t>& fetch_blocks() const { return fetch_blocks_; }
    const std::vector<LatteUniformBlockRef>& uniform_blocks() const {
        return uniform_blocks_;
    }

private:
    void note_push() {
        ++exec_depth_;
        if (exec_depth_ > 0) {
            max_exec_depth_ = std::max(max_exec_depth_, static_cast<uint32_t>(exec_depth_));
        }
    }
    void note_pop(uint32_t count) { exec_depth_ -= static_cast<int32_t>(count); }

    void emit_alu(std::ostringstream& output, uint32_t cf0, uint32_t cf1) {
        const size_t start = static_cast<size_t>(cf0 & 0x3FFFFFu) * 8;
        const uint32_t opcode = (cf1 >> 26) & 0xFu;
        if (opcode != 0x08 && opcode != 0x09 && opcode != 0x0A &&
            opcode != 0x0B && opcode != 0x0E && opcode != 0x0F) {
            throw std::runtime_error(unsupported(stage_, start, cf0, cf1));
        }
        if (opcode == 0x09) {
            note_push();
            output << "  execStack[execStackIndex++] = execActive;\n";
        }
        output << "  if (execActive) {\n";
        const uint32_t slots = ((cf1 >> 18) & 0x7Fu) + 1;
        kcache_[0] = ((cf1 >> 2) & 0xFFu) * 16u;
        kcache_[1] = ((cf1 >> 10) & 0xFFu) * 16u;
        kcache_banks_[0] = (cf0 >> 22) & 0xFu;
        kcache_banks_[1] = (cf0 >> 26) & 0xFu;
        size_t slot = 0;
        while (slot < slots) {
            std::vector<AluInstruction> group;
            for (uint32_t unit = 0; unit < 5 && slot < slots; ++unit, ++slot) {
                const size_t offset = start + slot * 8;
                AluInstruction instruction{word(program_, offset, stage_),
                                           word(program_, offset + 4, stage_)};
                group.push_back(instruction);
                if ((instruction.w0 >> 31) != 0) {
                    ++slot;
                    break;
                }
            }
            uint32_t literal_count = 0;
            for (const auto& instruction : group) {
                const uint32_t count = source_count(instruction);
                if (count > 0 && (instruction.w0 & 0x1FFu) == 253) {
                    literal_count = std::max(literal_count,
                                             ((instruction.w0 >> 10) & 3u) + 1);
                }
                if (count > 1 && ((instruction.w0 >> 13) & 0x1FFu) == 253) {
                    literal_count = std::max(literal_count,
                                             ((instruction.w0 >> 23) & 3u) + 1);
                }
                if (count > 2 && (instruction.w1 & 0x1FFu) == 253) {
                    literal_count = std::max(
                        literal_count, ((instruction.w1 >> 10) & 3u) + 1);
                }
            }
            std::vector<uint32_t> literals;
            literals.reserve(literal_count);
            for (uint32_t i = 0; i < literal_count; ++i) {
                literals.push_back(word(program_, start + slot * 8 + i * 4,
                                        stage_));
            }
            slot += (literal_count + 1) / 2;
            emit_group(output, group, literals);
        }
        output << "  }\n";
        if (opcode == 0x0A) {
            note_pop(1);
            output << "  execActive = execStack[--execStackIndex];\n";
        } else if (opcode == 0x0B) {
            note_pop(2);
            output << "  execStackIndex -= 2; "
                      "execActive = execStack[execStackIndex];\n";
        } else if (opcode == 0x0F) {
            output << "  if (execStack[execStackIndex - 1]) "
                      "execActive = !execActive;\n";
        } else if (opcode == 0x0E) {
            // ALU_BREAK, leave the loop when the clause's predicate
            // update cleared the exec mask (Cemu: aluBreak deferred).
            output << "  if (!execActive) break;\n";
        }
    }

    void emit_group(std::ostringstream& output,
                    const std::vector<AluInstruction>& group,
                    const std::vector<uint32_t>& literals) {
        const uint32_t group_id = group_index_++;
        std::ostringstream writes;
        size_t first_instruction = 0;
        const uint32_t group_opcode = group.empty()
                                          ? 0u
                                          : (group.front().w1 >> 7) & 0x7FFu;
        if (group_opcode == 0x52) {
            if (group.size() < 4) {
                throw std::runtime_error("Latte CUBE group must contain four lanes");
            }
            const auto x = source(group[1], 1, literals, kcache_, kcache_banks_, uniform_blocks_);
            const auto y = source(group[0], 1, literals, kcache_, kcache_banks_, uniform_blocks_);
            const auto z = source(group[0], 0, literals, kcache_, kcache_banks_, uniform_blocks_);
            output << "  vec3 cubeDir" << group_id << " = vec3(" << x << "," << y << "," << z << ");\n"
                   << "  vec3 cubeAbs" << group_id << " = abs(cubeDir" << group_id << ");\n"
                   << "  vec4 cubeResult" << group_id << ";\n"
                   << "  if (cubeAbs" << group_id << ".z >= max(cubeAbs" << group_id << ".x, cubeAbs" << group_id << ".y)) {\n"
                   << "    cubeResult" << group_id << " = vec4(-cubeDir" << group_id << ".y, cubeDir" << group_id << ".z < 0.0 ? -cubeDir" << group_id << ".x : cubeDir" << group_id << ".x, 2.0 * cubeDir" << group_id << ".z, " << (latte_cube_enabled() ? "float(" : "intBitsToFloat(") << "cubeDir" << group_id << ".z < 0.0 ? 5 : 4));\n"
                   << "  } else if (cubeAbs" << group_id << ".y >= cubeAbs" << group_id << ".x) {\n"
                   << "    cubeResult" << group_id << " = vec4(cubeDir" << group_id << ".y < 0.0 ? -cubeDir" << group_id << ".z : cubeDir" << group_id << ".z, cubeDir" << group_id << ".x, 2.0 * cubeDir" << group_id << ".y, " << (latte_cube_enabled() ? "float(" : "intBitsToFloat(") << "cubeDir" << group_id << ".y < 0.0 ? 3 : 2));\n"
                   << "  } else {\n"
                   << "    cubeResult" << group_id << " = vec4(-cubeDir" << group_id << ".y, cubeDir" << group_id << ".x < 0.0 ? cubeDir" << group_id << ".z : -cubeDir" << group_id << ".z, 2.0 * cubeDir" << group_id << ".x, " << (latte_cube_enabled() ? "float(" : "intBitsToFloat(") << "cubeDir" << group_id << ".x < 0.0 ? 1 : 0));\n  }\n";
            for (size_t i = 0; i < 4; ++i) {
                const auto& instruction = group[i];
                const uint32_t channel = (instruction.w1 >> 29) & 3u;
                if (((instruction.w1 >> 4) & 1u) != 0) {
                    writes << "  R[" << ((instruction.w1 >> 21) & 0x7Fu) << "]."
                           << kChannel[channel] << " = cubeResult" << group_id << "." << kChannel[i] << ";\n";
                }
                writes << "  PV." << kChannel[channel] << " = cubeResult" << group_id << "." << kChannel[i] << ";\n";
            }
            first_instruction = 4;
        } else if (group_opcode == 0x50 || group_opcode == 0x51) {
            if (group.size() < 4) {
                throw std::runtime_error(
                    "Latte DOT4 group must contain four lanes");
            }
            output << "  float dotResult" << group_id << " = ";
            for (size_t i = 0; i < 4; ++i) {
                if (i != 0) {
                    output << " + ";
                }
                const bool legacy_dot =
                    group_opcode == 0x50 && latte_mul_nonieee_op(4);
                output << (legacy_dot ? "latte_mul0(" : "(")
                       << source(group[i], 0, literals, kcache_,
                                 kcache_banks_, uniform_blocks_)
                       << (legacy_dot ? ", " : " * ")
                       << source(group[i], 1, literals, kcache_,
                                 kcache_banks_, uniform_blocks_)
                       << ")";
            }
            output << ";\n";
            for (size_t i = 0; i < 4; ++i) {
                const auto& instruction = group[i];
                if (((instruction.w1 >> 4) & 1u) != 0) {
                    writes << "  R[" << ((instruction.w1 >> 21) & 0x7Fu)
                           << "]." << kChannel[(instruction.w1 >> 29) & 3u]
                           << " = dotResult" << group_id << ";\n";
                }
            }
            writes << "  PV = vec4(dotResult" << group_id << ");\n";
            first_instruction = 4;
        }

        std::array<bool, 4> used{};
        used.fill(first_instruction != 0);
        for (size_t i = first_instruction; i < group.size(); ++i) {
            const auto& instruction = group[i];
            const uint32_t encoding = (instruction.w1 >> 15) & 7u;
            const uint32_t opcode =
                encoding == 0 ? (instruction.w1 >> 7) & 0x7FFu
                              : (instruction.w1 >> 13) & 0x1Fu;
            if (encoding == 0 && opcode == 0x1A) {
                continue;
            }

            if (encoding == 0 && opcode == 0x16) {
                const uint32_t channel = (instruction.w1 >> 29) & 3u;
                writes << "  AR." << kChannel[channel] << " = clamp(floor("
                       << source(instruction, 0, literals, kcache_,
                                 kcache_banks_, uniform_blocks_)
                       << "), -256.0, 255.0);\n";
                continue;
            }

            if (encoding == 0 && opcode == 0x18) {
                // MOVA_INT: AR = clamp(int(src), -256, 255); the source is
                // an integer bit pattern (R600 ISA; Cemu's MOVA_INT agrees).
                const uint32_t channel = (instruction.w1 >> 29) & 3u;
                writes << "  AR." << kChannel[channel]
                       << " = float(clamp(floatBitsToInt("
                       << source(instruction, 0, literals, kcache_,
                                 kcache_banks_, uniform_blocks_)
                       << "), -256, 255));\n";
                continue;
            }

            std::string predicate;
            std::string predicate_name;
            const auto first = source(instruction, 0, literals, kcache_,
                                      kcache_banks_, uniform_blocks_);
            std::string expression;
            if (encoding != 0) {
                const auto second =
                    source(instruction, 1, literals, kcache_, kcache_banks_,
                           uniform_blocks_);
                const auto third =
                    source(instruction, 2, literals, kcache_, kcache_banks_,
                           uniform_blocks_);
                if (opcode == 0x18) {
                    expression = "(" + first + " == 0.0 ? " + second +
                                 " : " + third + ")";
                } else if (opcode == 0x19) {
                    expression = "(" + first + " > 0.0 ? " + second +
                                 " : " + third + ")";
                } else if (opcode == 0x1A) {
                    expression = "(" + first + " >= 0.0 ? " + second +
                                 " : " + third + ")";
                } else if (opcode == 0x1C) {
                    expression = "(floatBitsToInt(" + first + ") == 0 ? " +
                                 second + " : " + third + ")";
                } else if (opcode == 0x1D) {
                    expression = "(floatBitsToInt(" + first + ") > 0 ? " +
                                 second + " : " + third + ")";
                } else if (opcode == 0x1E) {
                    expression = "(floatBitsToInt(" + first + ") >= 0 ? " +
                                 second + " : " + third + ")";
                } else {
                    if (opcode != 0x07 &&
                        (opcode < 0x10 || opcode > 0x17)) {
                        throw std::runtime_error(unsupported(
                            stage_, i * 8, instruction.w0, instruction.w1));
                    }
                    expression = (latte_mul_nonieee_op(2) &&
                                  opcode >= 0x10 && opcode <= 0x13)
                                     ? "latte_mul0(" + first + ", " + second +
                                           ") + " + third
                                     : first + " * " + second + " + " + third;
                    const uint32_t modifier =
                        opcode == 0x07 ? 0 : (opcode - 0x10) & 3u;
                    if (modifier == 1) {
                        expression = "2.0 * (" + expression + ")";
                    } else if (modifier == 2) {
                        expression = "4.0 * (" + expression + ")";
                    } else if (modifier == 3) {
                        expression = "0.5 * (" + expression + ")";
                    }
                }
            } else {
                const auto second =
                    source_count(instruction) > 1
                        ? source(instruction, 1, literals, kcache_,
                                 kcache_banks_, uniform_blocks_)
                        : std::string{};
                switch (opcode) {
                case 0x00: expression = first + " + " + second; break;
                case 0x01:
                    expression = latte_mul_nonieee_op(1)
                                     ? "latte_mul0(" + first + ", " + second + ")"
                                     : first + " * " + second;
                    break;
                case 0x02: expression = first + " * " + second; break;
                case 0x03:
                case 0x05:
                    expression = "max(" + first + ", " + second + ")";
                    break;
                case 0x04:
                case 0x06:
                    expression = "min(" + first + ", " + second + ")";
                    break;
                case 0x08:
                    expression =
                        "(" + first + " == " + second + " ? 1.0 : 0.0)";
                    break;
                case 0x09:
                    expression =
                        "(" + first + " > " + second + " ? 1.0 : 0.0)";
                    break;
                case 0x0C:
                    expression = "intBitsToFloat((" + first + " == " + second +
                                 " ? -1 : 0))";
                    break;
                case 0x0D:
                    expression = "intBitsToFloat((" + first + " > " + second +
                                 " ? -1 : 0))";
                    break;
                case 0x0E:
                    expression = "intBitsToFloat((" + first + " >= " + second +
                                 " ? -1 : 0))";
                    break;
                case 0x0F:
                    expression = "intBitsToFloat((" + first + " != " + second +
                                 " ? -1 : 0))";
                    break;
                case 0x0A:
                    expression =
                        "(" + first + " >= " + second + " ? 1.0 : 0.0)";
                    break;
                case 0x0B:
                    expression =
                        "(" + first + " != " + second + " ? 1.0 : 0.0)";
                    break;
                case 0x20: predicate = first + " == " + second; break;
                case 0x21: predicate = first + " > " + second; break;
                case 0x22: predicate = first + " >= " + second; break;
                case 0x23: predicate = first + " != " + second; break;
                case 0x42:
                    predicate = "floatBitsToInt(" + first +
                                ") == floatBitsToInt(" + second + ")";
                    break;
                case 0x43:
                    predicate = "floatBitsToInt(" + first +
                                ") > floatBitsToInt(" + second + ")";
                    break;
                case 0x44:
                    predicate = "floatBitsToInt(" + first +
                                ") >= floatBitsToInt(" + second + ")";
                    break;
                case 0x45:
                    predicate = "floatBitsToInt(" + first +
                                ") != floatBitsToInt(" + second + ")";
                    break;
                case 0x3A:
                    expression =
                        "uintBitsToFloat(floatBitsToInt(" + first +
                        ") == floatBitsToInt(" + second +
                        ") ? 0xFFFFFFFFu : 0u)";
                    break;
                case 0x3B:
                    expression =
                        "uintBitsToFloat(floatBitsToInt(" + first +
                        ") > floatBitsToInt(" + second +
                        ") ? 0xFFFFFFFFu : 0u)";
                    break;
                case 0x3C:
                    expression =
                        "uintBitsToFloat(floatBitsToInt(" + first +
                        ") >= floatBitsToInt(" + second +
                        ") ? 0xFFFFFFFFu : 0u)";
                    break;
                case 0x3D:
                    expression =
                        "uintBitsToFloat(floatBitsToInt(" + first +
                        ") != floatBitsToInt(" + second +
                        ") ? 0xFFFFFFFFu : 0u)";
                    break;
                case 0x3E:
                    expression =
                        "uintBitsToFloat(floatBitsToUint(" + first +
                        ") > floatBitsToUint(" + second +
                        ") ? 0xFFFFFFFFu : 0u)";
                    break;
                case 0x3F:
                    expression =
                        "uintBitsToFloat(floatBitsToUint(" + first +
                        ") >= floatBitsToUint(" + second +
                        ") ? 0xFFFFFFFFu : 0u)";
                    break;
                case 0x10: expression = "fract(" + first + ")"; break;
                case 0x11: expression = "trunc(" + first + ")"; break;
                case 0x12: expression = "ceil(" + first + ")"; break;
                case 0x14: expression = "floor(" + first + ")"; break;
                case 0x19: expression = first; break;
                case 0x13: expression = "roundEven(" + first + ")"; break;
                case 0x61: expression = "exp2(" + first + ")"; break;
                case 0x62:
                    expression = "log2(max(0.0, " + first + "))";
                    break;
                case 0x6A: expression = "sqrt(" + first + ")"; break;
                case 0x64:
                case 0x65:
                    expression = "clamp(1.0 / " + first +
                                 ", -3.4028234e38, 3.4028234e38)";
                    break;
                case 0x66: expression = "(1.0 / " + first + ")"; break;
                case 0x69: expression = "inversesqrt(" + first + ")"; break;
                // R700 scalar transcendental opcodes. Latte SIN/COS take the
                // angle in turns (the GX2 compiler range-reduces to [-pi, pi]
                // and then multiplies by 1/(2 pi) before SIN/COS); Cemu emits
                // sin(x / 0.1591549367). NWIIU_LATTE_TRIG_TURNS=1 does the
                // same; off keeps the old radians form.
                case 0x6E:
                case 0x6F:
                    expression = latte_trig_expression(opcode == 0x6E, first);
                    break;
                case 0x6B:
                    expression = "intBitsToFloat(int(" + first + "))";
                    break;
                case 0x6C:
                    expression = "float(floatBitsToInt(" + first + "))";
                    break;
                case 0x6D:
                    expression = "float(floatBitsToUint(" + first + "))";
                    break;
                case 0x70:
                    expression =
                        "intBitsToFloat(floatBitsToInt(" + first +
                        ") >> (floatBitsToUint(" + second + ") & 31u))";
                    break;
                case 0x71:
                    expression =
                        "uintBitsToFloat(floatBitsToUint(" + first +
                        ") >> (floatBitsToUint(" + second + ") & 31u))";
                    break;
                case 0x72:
                    expression =
                        "uintBitsToFloat(floatBitsToUint(" + first +
                        ") << (floatBitsToUint(" + second + ") & 31u))";
                    break;
                case 0x73:
                    expression =
                        "uintBitsToFloat(floatBitsToUint(" + first +
                        ") * floatBitsToUint(" + second + "))";
                    break;
                case 0x79:
                    expression = "uintBitsToFloat(uint(" + first + "))";
                    break;
                case 0x2C:
                    if (std::string_view(stage_) != "pixel") {
                        throw std::runtime_error("KILLE outside pixel shader");
                    }
                    output << "  if (" << first << " == " << second
                           << ") discard;\n";
                    continue;
                case 0x46:
                    if (std::string_view(stage_) != "pixel") {
                        throw std::runtime_error("KILLE_INT outside pixel shader");
                    }
                    output << "  if (floatBitsToInt(" << first
                           << ") == floatBitsToInt(" << second
                           << ")) discard;\n";
                    continue;
                case 0x49:
                    if (std::string_view(stage_) != "pixel") {
                        throw std::runtime_error("KILLNE_INT outside pixel shader");
                    }
                    output << "  if (floatBitsToInt(" << first
                           << ") != floatBitsToInt(" << second
                           << ")) discard;\n";
                    continue;
                case 0x34:
                    expression =
                        "uintBitsToFloat(floatBitsToUint(" + first +
                        ") + floatBitsToUint(" + second + "))";
                    break;
                case 0x30:
                    expression =
                        "uintBitsToFloat(floatBitsToUint(" + first +
                        ") & floatBitsToUint(" + second + "))";
                    break;
                case 0x31:
                    expression =
                        "uintBitsToFloat(floatBitsToUint(" + first +
                        ") | floatBitsToUint(" + second + "))";
                    break;
                case 0x32:
                    expression =
                        "uintBitsToFloat(floatBitsToUint(" + first +
                        ") ^ floatBitsToUint(" + second + "))";
                    break;
                case 0x33:
                    expression = "uintBitsToFloat(~floatBitsToUint(" + first + "))";
                    break;
                case 0x35:
                    expression =
                        "uintBitsToFloat(floatBitsToUint(" + first +
                        ") - floatBitsToUint(" + second + "))";
                    break;
                case 0x36:
                    expression = "intBitsToFloat(max(floatBitsToInt(" + first +
                                 "), floatBitsToInt(" + second + ")))";
                    break;
                case 0x37:
                    expression = "intBitsToFloat(min(floatBitsToInt(" + first +
                                 "), floatBitsToInt(" + second + ")))";
                    break;
                case 0x38:
                    expression = "uintBitsToFloat(max(floatBitsToUint(" + first +
                                 "), floatBitsToUint(" + second + ")))";
                    break;
                case 0x39:
                    expression = "uintBitsToFloat(min(floatBitsToUint(" + first +
                                 "), floatBitsToUint(" + second + ")))";
                    break;
                case 0x74:  // MULHI_INT
                    expression =
                        "intBitsToFloat(mulhi_i(floatBitsToInt(" + first +
                        "), floatBitsToInt(" + second + ")))";
                    break;
                case 0x76:  // MULHI_UINT
                    expression =
                        "uintBitsToFloat(mulhi_u(floatBitsToUint(" + first +
                        "), floatBitsToUint(" + second + ")))";
                    break;
                case 0x63: expression = "log2(" + first + ")"; break;
                case 0x67:
                case 0x68:
                    expression = "clamp(inversesqrt(" + first +
                                 "), -3.4028234e38, 3.4028234e38)";
                    break;
                case 0x2D:
                case 0x2E:
                case 0x2F:
                case 0x40:
                case 0x41:
                case 0x47:
                case 0x48: {
                    if (std::string_view(stage_) != "pixel") {
                        throw std::runtime_error("KILL outside pixel shader");
                    }
                    std::string a = first, b = second;
                    if (opcode == 0x40 || opcode == 0x41) {
                        a = "floatBitsToUint(" + first + ")";
                        b = "floatBitsToUint(" + second + ")";
                    } else if (opcode == 0x47 || opcode == 0x48) {
                        a = "floatBitsToInt(" + first + ")";
                        b = "floatBitsToInt(" + second + ")";
                    }
                    const char* cmp = (opcode == 0x2D || opcode == 0x40 ||
                                       opcode == 0x47) ? " > "
                                      : opcode == 0x2F ? " != " : " >= ";
                    output << "  if (" << a << cmp << b << ") discard;\n";
                    continue;
                }
                default:
                    throw std::runtime_error(unsupported(
                        stage_, i * 8, instruction.w0, instruction.w1));
                }
                if (!predicate.empty()) {
                    predicate_name = "pred" + std::to_string(group_id) + "_" +
                                     std::to_string(i);
                    output << "  bool " << predicate_name << " = " << predicate
                           << ";\n";
                    expression =
                        opcode >= 0x42
                            ? "uintBitsToFloat(" + predicate_name +
                                  " ? 0xFFFFFFFFu : 0u)"
                            : "(" + predicate_name + " ? 1.0 : 0.0)";
                }
                switch ((instruction.w1 >> 5) & 3u) {
                case 1: expression = "2.0 * (" + expression + ")"; break;
                case 2: expression = "4.0 * (" + expression + ")"; break;
                case 3: expression = "0.5 * (" + expression + ")"; break;
                default: break;
                }
            }
            if ((instruction.w1 >> 31) != 0) {
                expression = "clamp(" + expression + ", 0.0, 1.0)";
            }

            const uint32_t channel = (instruction.w1 >> 29) & 3u;
            const bool scalar =
                (encoding == 0 && is_transcendental(opcode)) || used[channel];
            used[channel] = true;
            output << "  float alu" << group_id << "_" << i << " = "
                   << expression << ";\n";
            if (encoding != 0 || ((instruction.w1 >> 4) & 1u) != 0) {
                writes << "  R[" << ((instruction.w1 >> 21) & 0x7Fu) << "]."
                       << kChannel[channel] << " = alu" << group_id << "_" << i
                       << ";\n";
            }
            if (predicate_name.empty()) {
                if (scalar) {
                    writes << "  PS = alu" << group_id << "_" << i << ";\n";
                } else {
                    writes << "  PV." << kChannel[channel] << " = alu"
                           << group_id << "_" << i << ";\n";
                }
            }
            if (encoding == 0 && ((instruction.w1 >> 2) & 3u) != 0) {
                if (predicate_name.empty()) {
                    throw std::runtime_error(
                        "unsupported Latte predicate mask update");
                }
                if (((instruction.w1 >> 3) & 1u) != 0) {
                    writes << "  predicateState = " << predicate_name << ";\n";
                }
                if (((instruction.w1 >> 2) & 1u) != 0) {
                    writes << "  execActive = " << predicate_name << ";\n";
                }
            }
        }
        output << writes.str();
    }

    void emit_texture(std::ostringstream& output, uint32_t address,
                      uint32_t cf) {
        const uint32_t count = ((cf >> 10) & 7u) +
                               (((cf >> 19) & 1u) << 3) + 1;
        for (uint32_t i = 0; i < count; ++i) {
            const size_t offset = static_cast<size_t>(address) * 8 + i * 16;
            const uint32_t w0 = word(program_, offset, stage_);
            const uint32_t w1 = word(program_, offset + 4, stage_);
            const uint32_t w2 = word(program_, offset + 8, stage_);
            const uint32_t opcode = w0 & 0x1Fu;
            const uint32_t resource = (w0 >> 8) & 0xFFu;
            const uint32_t source_gpr = (w0 >> 16) & 0x7Fu;
            const uint32_t destination = w1 & 0x7Fu;
            auto record_sampler = [&] {
                if (std::find(samplers_.begin(), samplers_.end(), resource) ==
                    samplers_.end()) {
                    samplers_.push_back(resource);
                }
            };
            auto emit_tex_result = [&](const std::string& value,
                                       const char* source_type) {
                // Results are written only while the exec mask is active;
                // the sample itself stays unconditional so implicit
                // derivatives remain defined.
                output << "    if (execActive) {\n";
                for (uint32_t channel = 0; channel < 4; ++channel) {
                    const uint32_t selector = (w1 >> (9 + channel * 3)) & 7u;
                    if (selector == 7) {
                        continue;
                    }
                    output << "      R[" << destination << "]."
                           << kChannel[channel] << " = ";
                    if (selector < 4) {
                        if (std::string_view(source_type) == "int") {
                            output << "intBitsToFloat(" << value << "."
                                   << kChannel[selector] << ")";
                        } else {
                            output << value << "." << kChannel[selector];
                        }
                    } else if (selector == 4) {
                        output << "0.0";
                    } else if (selector == 5) {
                        output << "1.0";
                    } else {
                        throw std::runtime_error(
                            "unsupported Latte TEX destination selector");
                    }
                    output << ";\n";
                }
                output << "    }\n";
            };
            if (opcode == 0x07 || opcode == 0x08) { // GET_GRADIENTS_H/V
                if (std::string_view(stage_) != "pixel") {
                    throw std::runtime_error(
                        "vertex texture-gradient instruction unsupported");
                }
                output << "  { vec4 gradient = "
                       << (opcode == 0x07 ? "dFdx" : "dFdy") << "(vec4(";
                for (uint32_t channel = 0; channel < 4; ++channel) {
                    if (channel != 0) {
                        output << ", ";
                    }
                    output << selected("R[" + std::to_string(source_gpr) + "]",
                                       (w2 >> (20 + channel * 3)) & 7u);
                }
                output << "));\n";
                emit_tex_result("gradient", "float");
                output << "  }\n";
                continue;
            }
            if (opcode == 0x04) { // GET_TEXTURE_RESINFO
                record_sampler();
                const std::string lod = selected(
                    "R[" + std::to_string(source_gpr) + "]",
                    (w2 >> 29) & 7u);
                output << "  { int levels = textureQueryLevels(tex" << resource
                       << "); int mip = clamp(floatBitsToInt(" << lod
                       << "), 0, levels - 1);\n"
                          "    ivec4 info = ivec4(textureSize(tex"
                       << resource
                       << (slot_array(resource) ? ", mip), levels);\n"  // (w, h, slices, mips)
                                                : ", mip), 0, levels);\n");
                emit_tex_result("info", "int");
                output << "  }\n";
                continue;
            }
            if (opcode == 0x03) {  // LD: texel fetch, integer coordinates (src x/y), mip = src w
                // Cemu LatteDecompilerEmitGLSL: texelFetch(tex, ivec2(x, y), w) on the raw
                // integer register bits; no sampler state. The mip and the coordinates are
                // clamped into the texture (GLSL leaves an out-of-range fetch undefined).
                if (slot_cube(resource)) {
                    throw std::runtime_error("Latte TEX LD on a cube texture unsupported");
                }
                if ((w2 & 0x7FFFu) != 0) {
                    throw std::runtime_error("Latte TEX LD with a texel offset unsupported");
                }
                record_sampler();
                const std::string rs = "R[" + std::to_string(source_gpr) + "]";
                const bool ld_array = slot_array(resource);  // wwhd2: slice = src z
                output << "  { int ldLevels = textureQueryLevels(tex" << resource
                       << "); int ldMip = clamp(floatBitsToInt(" << selected(rs, (w2 >> 29) & 7u)
                       << "), 0, max(ldLevels - 1, 0));\n"
                       << "    ivec2 ldCoord = clamp(ivec2(floatBitsToInt(" << selected(rs, (w2 >> 20) & 7u)
                       << "), floatBitsToInt(" << selected(rs, (w2 >> 23) & 7u)
                       << ")), ivec2(0), max(textureSize(tex" << resource << ", ldMip)"
                       << (ld_array ? ".xy" : "") << " - 1, ivec2(0)));\n";
                if (ld_array) {
                    output << "    vec4 texel = texelFetch(tex" << resource
                           << ", ivec3(ldCoord, floatBitsToInt(" << selected(rs, (w2 >> 26) & 7u)
                           << ")), ldMip);\n";
                } else {
                    output << "    vec4 texel = texelFetch(tex" << resource << ", ldCoord, ldMip);\n";
                }
                emit_resource_swizzle(output, resource);
                emit_tex_result("texel", "float");
                output << "  }\n";
                continue;
            }
            if (opcode == 0 && ((w0 >> 8) & 0xFFu) >= 0x80u) {
                // VTX_INST_FETCH from a uniform block (resource 0x80+n)
                const uint32_t block = ((w0 >> 8) & 0xFFu) - 0x80u;
                auto found = std::find(fetch_blocks_.begin(),
                                       fetch_blocks_.end(), block);
                if (found == fetch_blocks_.end()) {
                    if (!fetch_blocks_.empty()) {
                        throw std::runtime_error(
                            "more than one Latte uniform-block fetch");
                    }
                    found = fetch_blocks_.insert(fetch_blocks_.end(), block);
                }
                const uint32_t fb = static_cast<uint32_t>(
                    found - fetch_blocks_.begin());
                const uint32_t src = (w0 >> 16) & 0x7Fu;
                const uint32_t dst = w1 & 0x7Fu;
                const uint32_t offset_vec = (w2 & 0xFFFFu) / 16u;
                output << "  { vec4 f = fb" << fb << "[clamp(floatBitsToInt(R["
                       << src << "]." << kChannel[(w0 >> 24) & 3u] << ") + "
                       << offset_vec << ", 0, " << (kLatteFetchBlockVectors - 1)
                       << ")];\n";
                output << "    if (execActive) {\n";
                for (uint32_t i = 0; i < 4; ++i) {
                    const uint32_t sel = (w1 >> (9 + i * 3)) & 7u;
                    if (sel < 4) {
                        output << "    R[" << dst << "]." << kChannel[i]
                               << " = f." << kChannel[sel] << ";\n";
                    } else if (sel == 4) {
                        output << "    R[" << dst << "]." << kChannel[i]
                               << " = 0.0;\n";
                    } else if (sel == 5) {
                        output << "    R[" << dst << "]." << kChannel[i]
                               << " = 1.0;\n";
                    }
                }
                output << "    }\n  }\n";
                continue;
            }
            if (opcode == 0x18 && latte_sample_c_enabled()) {
                // wwhd2 NWIIU_TEX_SAMPLE_C: SAMPLE_C = depth-compare sample.
                // Manual compare (LEQUAL, reference = src.w) on the raw depth
                // texel; no hardware PCF. Result replicated to all channels.
                const uint32_t sampler_c = (w2 >> 15) & 0x1Fu;
                if (resource != sampler_c) {
                    throw std::runtime_error("separate Latte resource/sampler slots unsupported");
                }
                record_sampler();
                const std::string rs = "R[" + std::to_string(source_gpr) + "]";
                const bool c_array = slot_array(resource);
                output << "  { float cmpd = texture(tex" << resource
                       << (c_array ? ", vec3(" : ", vec2(") << selected(rs, (w2 >> 20) & 7u) << ", "
                       << selected(rs, (w2 >> 23) & 7u)
                       << (c_array ? ", " + selected(rs, (w2 >> 26) & 7u) : std::string{})
                       << ")).r;\n"
                       << "    vec4 texel = vec4(" << rs
                       << ".w <= cmpd ? 1.0 : 0.0);\n";
            } else if (opcode == 0x0F && latte_fetch4_enabled()) {
                // FETCH4: the red channel of the 2x2 footprint, (x,y,z,w) =
                // texels (i-,j+) (i+,j+) (i+,j-) (i-,j-) = textureGather order.
                const uint32_t sampler = (w2 >> 15) & 0x1Fu;
                if (resource != sampler) {
                    throw std::runtime_error("separate Latte resource/sampler slots unsupported");
                }
                record_sampler();
                const bool g_array = slot_array(resource);
                output << "  { vec4 texel = textureGather(tex" << resource
                       << (g_array ? ", vec3(vec2(0.0001) + vec2(" : ", vec2(0.0001) + vec2(")
                       << selected("R[" + std::to_string(source_gpr) + "]",
                                   (w2 >> 20) & 7u)
                       << ", "
                       << selected("R[" + std::to_string(source_gpr) + "]",
                                   (w2 >> 23) & 7u)
                       << (g_array ? "), " + selected("R[" + std::to_string(source_gpr) + "]",
                                                     (w2 >> 26) & 7u) + ")"
                                   : std::string(")"))
                       << ");\n";
            }
            if ((opcode == 0x18 && latte_sample_c_enabled()) ||
                (opcode == 0x0F && latte_fetch4_enabled())) {
                emit_tex_result("texel", "float");
                output << "  }\n";
                continue;
            }
            if (opcode != 0x0F && opcode != 0x10 && opcode != 0x11 &&
                opcode != 0x12 && opcode != 0x13) {
                throw std::runtime_error(
                    unsupported("pixel TEX", offset, w0, w1));
            }
            const uint32_t sampler = (w2 >> 15) & 0x1Fu;
            if (resource != sampler) {
                throw std::runtime_error("separate Latte resource/sampler slots unsupported");
            }
            record_sampler();
            const bool is_cube = slot_cube(resource);
            // wwhd2 NWIIU_TEX_ARRAY: 2D array slot sampled at (s, t, slice);
            // the sampler2DArray lookup rounds and clamps the slice itself.
            const bool is_array = !is_cube && slot_array(resource);
            output << "  { vec4 texel = "
                   << (opcode == 0x11 || opcode == 0x13 ? "textureLod(tex"
                                                       : "texture(tex")
                   << resource << (is_cube || is_array ? ", vec3(" : ", vec2(")
                   << selected("R[" + std::to_string(source_gpr) + "]",
                               (w2 >> 20) & 7u)
                   << (is_cube ? " - 1.0, " : ", ")
                   << selected("R[" + std::to_string(source_gpr) + "]",
                               (w2 >> 23) & 7u)
                   << (is_cube ? " - 1.0, floor(" : is_array ? ", " : "")
                   << (is_cube ? selected("R[" + std::to_string(source_gpr) + "]",
                                          (w2 >> 26) & 7u) + " + 0.5)"
                       : is_array ? selected("R[" + std::to_string(source_gpr) + "]",
                                             (w2 >> 26) & 7u)
                               : std::string{})
                   << ")";
            if (opcode == 0x12) {  // SAMPLE_LB: bias = src.w + lod_bias (1.3.3 fixed)
                int32_t lod_bias = static_cast<int32_t>((w1 >> 21) & 0x7Fu);
                if (lod_bias >= 64) lod_bias -= 128;
                output << ", R[" << source_gpr << "].w + "
                       << (static_cast<float>(lod_bias) / 8.0f);
            } else if (opcode == 0x11) {
                output << ", R[" << source_gpr << "].w";
            } else if (opcode == 0x13) {
                output << ", 0.0";
            }
            output << ");\n";
            emit_resource_swizzle(output, resource);
            emit_tex_result("texel", "float");
            output << "  }\n";
        }
    }

    // wwhd4 NWIIU_RT_COMP_MAP: the texture's GX2 component select applied in
    // the shader from the per-slot uniform rsw (identity for textures whose
    // pixels were already swizzled on upload).
    void emit_resource_swizzle(std::ostringstream& output, uint32_t resource) const {
        if (!latte_rt_comp_map_enabled() || std::string_view(stage_) != "pixel" ||
            resource >= kLatteRtCompMapSlots) {
            return;
        }
        output << "    texel = latte_rsw(texel, rsw[" << (resource >> 2) << "]["
               << (resource & 3u) << "]);\n";
    }

    void emit_export(std::ostringstream& output, uint32_t w0, uint32_t w1) {
        const uint32_t base0 = w0 & 0x1FFFu;
        const uint32_t type = (w0 >> 13) & 3u;
        const uint32_t gpr0 = (w0 >> 15) & 0x7Fu;
        // pmfix NWIIU_EXPORT_BURST: one CF export instruction can export
        // burst+1 consecutive registers to consecutive array slots.
        const uint32_t count =
            latte_export_burst_enabled() ? ((w1 >> 17) & 0xFu) + 1u : 1u;
        for (uint32_t step = 0; step < count; ++step) {
            emit_export_one(output, w0, w1, type, base0 + step, gpr0 + step);
        }
    }

    void emit_export_one(std::ostringstream& output, uint32_t w0, uint32_t w1,
                         uint32_t type, uint32_t base, uint32_t gpr) {
        static_cast<void>(w0);
        std::string value = "vec4(";
        for (uint32_t i = 0; i < 4; ++i) {
            if (i != 0) {
                value += ", ";
            }
            value += selected("R[" + std::to_string(gpr) + "]",
                              (w1 >> (i * 3)) & 7u);
        }
        value += ")";
        if (std::string{stage_} == "vertex") {
            if (type == 1 && base == 60) {
                output << "  gl_Position = " << value << ";\n";
            } else if (type == 1 && base >= 61 && base <= 63) {
                // POS1..3: point size / edge flag / layer; only point size is used
                if (base == 61) {
                    output << "  gl_PointSize = "
                           << selected("R[" + std::to_string(gpr) + "]", w1 & 7u) << ";\n";
                }
            } else if (type == 2 && base < 32) {
                output << "  v" << base << " = " << value << ";\n";
            } else {
                throw std::runtime_error("unsupported Latte vertex export");
            }
        } else if (type == 0 && base < 8) {
            output << "  outColor" << static_cast<uint32_t>(color_slot_[base])
                   << " = " << value << ";\n";
        } else if ((type == 0 || type == 1) && base == 61) {
            // pixel export array base 61 = Z (Cemu: depth export; R600 ISA SQ_EXPORT_PIXEL)
            output << "  gl_FragDepth = " << selected("R[" + std::to_string(gpr) + "]", w1 & 7u)
                   << ";\n";
        } else {
            throw std::runtime_error(
                "unsupported Latte pixel export type=" +
                std::to_string(type) + " base=" + std::to_string(base));
        }
    }

    const char* stage_;
    std::span<const uint8_t> program_;
    uint8_t color_slot_[8] = {0, 1, 2, 3, 4, 5, 6, 7};
    uint32_t cube_mask_{};
    int32_t exec_depth_{};
    uint32_t max_exec_depth_{};
    std::vector<uint32_t> samplers_;
    std::array<uint32_t, 2> kcache_{};
    std::array<uint32_t, 2> kcache_banks_{};
    std::vector<LatteUniformBlockRef> uniform_blocks_;
    std::vector<uint32_t> fetch_blocks_;
    uint32_t group_index_{};
};

constexpr const char* kMulHiHelpers =
    "uint mulhi_u(uint a, uint b) { uint hi, lo; umulExtended(a, b, hi, lo); return hi; }\n"
    "int mulhi_i(int a, int b) { int hi, lo; imulExtended(a, b, hi, lo); return hi; }\n";

std::vector<uint32_t> compile(const std::string& source,
                              shaderc_shader_kind kind, const char* name) {
    shaderc::Compiler compiler;
    shaderc::CompileOptions options;
    options.SetTargetEnvironment(shaderc_target_env_vulkan,
                                 shaderc_env_version_vulkan_1_0);
    options.SetTargetSpirv(shaderc_spirv_version_1_0);
    options.SetWarningsAsErrors();
    const auto result = compiler.CompileGlslToSpv(source, kind, name, options);
    if (result.GetCompilationStatus() != shaderc_compilation_status_success) {
        throw std::runtime_error(std::string{name} + ": " +
                                 result.GetErrorMessage() + "\n" + source);
    }
    return {result.cbegin(), result.cend()};
}
} // namespace

uint32_t latte_format_components(uint32_t data_format) { return components(data_format); }

size_t latte_program_extent(std::span<const uint8_t> program) {
    size_t extent = 0;
    auto read = [&](size_t offset, uint32_t& value) {
        if (offset > program.size() || program.size() - offset < 4) return false;
        value = static_cast<uint32_t>(program[offset]) | (static_cast<uint32_t>(program[offset + 1]) << 8) |
                (static_cast<uint32_t>(program[offset + 2]) << 16) |
                (static_cast<uint32_t>(program[offset + 3]) << 24);
        return true;
    };
    for (size_t cf = 0;; cf += 8) {
        uint32_t w0 = 0, w1 = 0;
        if (!read(cf, w0) || !read(cf + 4, w1)) break;
        extent = std::max(extent, cf + 8);
        const uint32_t type = (w1 >> 28) & 3u;
        const uint32_t opcode = (w1 >> 23) & 0x7Fu;
        if (type == 2 || type == 3) {
            const size_t slots = ((w1 >> 18) & 0x7Fu) + 1;
            extent = std::max(extent, static_cast<size_t>(w0 & 0x3FFFFFu) * 8 + slots * 8);
        } else if (type == 0 && (opcode == 1 || opcode == 2 || opcode == 3)) {
            const size_t count = ((w1 >> 10) & 7u) + (((w1 >> 19) & 1u) << 3) + 1;
            extent = std::max(extent, static_cast<size_t>(w0) * 8 + count * 16);
        }
        if (((type == 0 || type == 1) && ((w1 >> 21) & 1u) != 0) || (opcode == 0x14 && type == 0)) break;
    }
    return extent;
}

uint32_t latte_pixel_output_mask(std::span<const uint8_t> program, bool burst,
                                 const uint8_t* slot_map) {
    uint32_t mask = 0;
    for (size_t cf = 0; cf + 8 <= program.size(); cf += 8) {
        const auto read = [&](size_t offset) {
            return static_cast<uint32_t>(program[offset]) |
                   (static_cast<uint32_t>(program[offset + 1]) << 8) |
                   (static_cast<uint32_t>(program[offset + 2]) << 16) |
                   (static_cast<uint32_t>(program[offset + 3]) << 24);
        };
        const uint32_t w0 = read(cf);
        const uint32_t w1 = read(cf + 4);
        const uint32_t type = (w1 >> 28) & 3u;
        const uint32_t opcode = (w1 >> 23) & 0x7Fu;
        if (type == 1) {
            const uint32_t export_type = (w0 >> 13) & 3u;
            const uint32_t base = w0 & 0x1FFFu;
            const uint32_t count = burst ? ((w1 >> 17) & 0xFu) + 1u : 1u;
            for (uint32_t step = 0; step < count; ++step) {
                if (export_type == 0 && base + step < 8) {
                    mask |= 1u << (slot_map != nullptr ? slot_map[base + step]
                                                       : base + step);
                }
            }
        }
        if (((type == 0 || type == 1) && ((w1 >> 21) & 1u) != 0) ||
            (opcode == 0x14 && type == 0)) {
            break;
        }
    }
    return mask;
}

LatteTranslation latte_depth_view_translation() {
    LatteTranslation result;
    const std::string vertex =
        "#version 450\n"
        "layout(std140, set=1, binding=0) uniform VsRegs { vec4 c[1]; };\n"
        "layout(location=0) out vec4 v0;\n"
        "void main() {\n"
        "  vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));\n"
        "  v0 = vec4(p.x, 1.0 - p.y, 0.0, 1.0) + c[0] * 0.0;\n"
        "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
        "}\n";
    const std::string fragment =
        "#version 450\n"
        "layout(location=0) in vec4 v0;\n"
        "layout(location=0) out vec4 outColor0;\n"
        "layout(std140, set=3, binding=0) uniform PsRegs { vec4 c[1]; };\n"
        "layout(set=2, binding=0) uniform sampler2D tex0;\n"
        "void main() {\n"
        "  float d = clamp(texture(tex0, v0.xy).r, 0.0, 1.0);\n"
        "  float q = floor(d * 255.0 + 0.0001);\n"
        "  outColor0 = vec4(q / 255.0, clamp(d * 255.0 - q, 0.0, 1.0), 0.0, 1.0) + c[0] * 0.0;\n"
        "}\n";
    result.vertex_glsl = vertex;
    result.fragment_glsl = fragment;
    result.vertex_spirv = compile(vertex, shaderc_glsl_vertex_shader, "depth view vertex");
    result.fragment_spirv = compile(fragment, shaderc_glsl_fragment_shader, "depth view pixel");
    result.ps_sampler_slots = {0};
    result.cache_key = {0xDE97F1E1D0000001ull, 0xDE97F1E1D0000002ull};
    return result;
}

LatteTranslation latte_depth_bits_view_translation() {
    LatteTranslation result = latte_depth_view_translation();
    const std::string fragment =
        "#version 450\n"
        "layout(location=0) in vec4 v0;\n"
        "layout(location=0) out vec4 outColor0;\n"
        "layout(std140, set=3, binding=0) uniform PsRegs { vec4 c[1]; };\n"
        "layout(set=2, binding=0) uniform sampler2D tex0;\n"
        "void main() {\n"
        "  float d = texelFetch(tex0, ivec2(gl_FragCoord.xy), 0).r;\n"
        "  outColor0 = unpackUnorm4x8(floatBitsToUint(d)) + c[0] * 0.0;\n"
        "}\n";
    result.fragment_glsl = fragment;
    result.fragment_spirv =
        compile(fragment, shaderc_glsl_fragment_shader, "depth bits view pixel");
    result.cache_key = {0xDE97F1E1D0000003ull, 0xDE97F1E1D0000004ull};
    return result;
}

uint32_t decode_latte_vertex_word(uint32_t word, uint32_t endian) {
    switch (endian) {
    case 0:
        return ((word & 0x000000FFu) << 24) |
               ((word & 0x0000FF00u) << 8) |
               ((word & 0x00FF0000u) >> 8) |
               ((word & 0xFF000000u) >> 24);
    case 1:
        return (word << 16) | (word >> 16);
    case 2:
        return word;
    default:
        throw std::runtime_error("invalid Latte vertex endian mode");
    }
}

std::vector<LatteFetchRate> latte_fetch_rates(std::span<const uint8_t> program) {
    std::vector<LatteFetchRate> out;
    if (program.size() < 16) return out;
    const uint32_t address = word(program, 0, "fetch");
    const uint32_t cf = word(program, 4, "fetch");
    if (((cf >> 23) & 0x7Fu) != 3) return out;
    const uint32_t count = ((cf >> 10) & 7u) + (((cf >> 19) & 1u) << 3) + 1;
    for (uint32_t i = 0; i < count; ++i) {
        const size_t offset = static_cast<size_t>(address) * 8 + i * 16;
        if (offset + 8 > program.size()) break;
        const uint32_t w0 = word(program, offset, "fetch");
        const uint32_t w1 = word(program, offset + 4, "fetch");
        if ((w0 & 0x1Fu) != 1) break;
        out.push_back({w1 & 0xFFu, ((w0 >> 5) & 3u) == 1u, (w0 >> 24) & 3u});
    }
    return out;
}

std::vector<LatteVertexInput> latte_vertex_inputs(
    std::span<const uint8_t> fetch_program, std::span<const uint32_t> vs_regs) {
    std::vector<LatteVertexInput> inputs = parse_fetch(fetch_program);
    if (vs_regs.size() > 17) {
        const size_t semantic_count =
            std::min<size_t>({vs_regs[16], 32, vs_regs.size() - 17});
        const auto semantics = vs_regs.subspan(17, semantic_count);
        std::erase_if(inputs, [&](const LatteVertexInput& value) {
            return std::none_of(
                semantics.begin(), semantics.end(), [&](uint32_t semantic) {
                    return (semantic & 0xFFu) == value.semantic;
                });
        });
    }
    return inputs;
}

LatteStage translate_vertex_stage(std::span<const uint8_t> vs_program,
                                  std::span<const uint32_t> vs_regs,
                                  std::span<const LatteVertexInput> vertex_inputs) {
    LatteStage result;
    Emitter vertex_emitter("vertex", vs_program);
    std::ostringstream vertex_body;
    vertex_emitter.emit(vertex_body);
    result.sampler_slots = vertex_emitter.samplers();
    result.uniform_blocks = vertex_emitter.uniform_blocks();
    result.fetch_blocks = vertex_emitter.fetch_blocks();

    std::ostringstream vertex;
    vertex << "#version 450\n";
    if (latte_pos_invariant_enabled()) {
        vertex << "invariant gl_Position;\n";
    }
    for (const auto& value : vertex_inputs) {
        vertex << "layout(location=" << value.semantic << ") in "
               << vector_type(components(value.data_format)) << " a"
               << value.semantic << ";\n";
    }
    std::string spi_zero;  // outputs no parameter feeds (set to 0 in main)
    {
        int32_t spi_loc[30];
        const bool spi_map = latte_spi_map_enabled();
        bool fed[30] = {};
        if (spi_map) {
            latte_vs_out_locations(vs_regs, spi_loc);
            for (const int32_t l : spi_loc) {
                if (l >= 0) {
                    fed[l] = true;
                }
            }
        }
        for (uint32_t location = 0; location < 30; ++location) {
            if (!spi_map) {
                vertex << "layout(location=" << location << ") out vec4 v"
                       << location << ";\n";
                continue;
            }
            if (spi_loc[location] >= 0) {
                vertex << "layout(location=" << spi_loc[location]
                       << ") out vec4 v" << location << ";\n";
            } else {
                vertex << "vec4 v" << location << ";\n";  // not consumed
            }
            if (!fed[location]) {
                vertex << "layout(location=" << location << ") out vec4 vz"
                       << location << ";\n";
                spi_zero += "  vz" + std::to_string(location) + " = vec4(0.0);\n";
            }
        }
    }
    vertex << "layout(std140, set=1, binding=0) uniform VsRegs { "
              "vec4 c[256]; vec4 b["
           << std::max<size_t>(1, result.uniform_blocks.size())
           << "]; ";
    for (size_t i = 0; i < result.fetch_blocks.size(); ++i) {
        vertex << "vec4 fb" << i << "[" << kLatteFetchBlockVectors << "]; ";
    }
    // NWIIU_RASTER_STATE: last vector zm.x = 1 remaps Latte GL-style clip z
    // [-w,w] to SDL_GPU's [0,w] (0 when the guest set half-Z clip).
    const bool raster_z =
        raster_state_enabled(NWII_CACHED_GETENV("NWIIU_RASTER_STATE"));
    if (raster_z) {
        vertex << "vec4 zm; ";
    }
    vertex << "};\n";
    for (size_t i = 0; i < result.sampler_slots.size(); ++i) {
        vertex << "layout(set=2, binding=" << i
               << ") uniform sampler2D tex" << result.sampler_slots[i]
               << ";\n";
    }
    vertex << kMulHiHelpers << (latte_mul_nonieee_enabled() ? latte_mul0_helper_text() : "") << "void main() {\n"
              "  vec4 R[128]; vec4 PV=vec4(0.0); float PS=0.0;\n"
              "  vec4 AR=vec4(0.0);\n"
              "  bool execActive=true, predicateState=false; "
              "bool execStack[" << latte_exec_stack_size(vertex_emitter.max_exec_depth())
           << "]; int execStackIndex=0;\n";
    vertex << spi_zero;
    vertex << "  for (int i = 0; i < 128; ++i) R[i] = vec4(0.0);\n"
              "  R[0] = vec4(intBitsToFloat(gl_VertexIndex), 0.0, 0.0, "
              "intBitsToFloat(gl_InstanceIndex));\n";
    for (const auto& value : vertex_inputs) {
        uint32_t gpr = value.semantic + 1;
        if (vs_regs.size() > 17) {
            const size_t semantic_count =
                std::min<size_t>({vs_regs[16], 32, vs_regs.size() - 17});
            bool found = false;
            for (size_t index = 0; index < semantic_count; ++index) {
                if ((vs_regs[17 + index] & 0xFFu) == value.semantic) {
                    gpr = static_cast<uint32_t>(index + 1);
                    found = true;
                    break;
                }
            }
            if (!found) {
                throw std::runtime_error("unmapped Latte vertex semantic " +
                                         std::to_string(value.semantic));
            }
        }
        vertex << "  R[" << gpr << "] = vec4(";
        for (uint32_t i = 0; i < 4; ++i) {
            if (i != 0) {
                vertex << ", ";
            }
            vertex << selected("a" + std::to_string(value.semantic),
                               value.dst_sel[i]);
        }
        vertex << ");\n";
    }
    vertex << vertex_body.str();
    if (raster_z) {
        vertex << "  gl_Position.z = mix(gl_Position.z, "
                  "(gl_Position.z + gl_Position.w) * 0.5, zm.x);\n";
    }
    if (NWII_CACHED_GETENV("NWIIU_GPU_DEBUG_SOLID") != nullptr ||
        NWII_CACHED_GETENV("NWIIU_GPU_DEBUG_VERTEX") != nullptr) {
        vertex << "  const vec2 debugPositions[4] = vec2[4]("
                  "vec2(-1.0,-1.0),vec2(1.0,-1.0),"
                  "vec2(-1.0,1.0),vec2(1.0,1.0));\n"
                  "  gl_Position = vec4(debugPositions[gl_VertexIndex & 3],"
                  "0.0,1.0);\n";
    }
    vertex << "}\n";
    result.glsl = vertex.str();
    result.spirv = compile(result.glsl, shaderc_glsl_vertex_shader, "Latte vertex");
    return result;
}

namespace {
std::atomic<int> g_kcache_rel_override{-1};
}

void latte_set_kcache_rel_for_test(int value) { g_kcache_rel_override = value; }

bool latte_kcache_rel_enabled() {
    static const bool env_on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_KCACHE_REL");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    const int o = g_kcache_rel_override.load();
    return o >= 0 ? o != 0 : env_on;
}

bool latte_alpha_test_enabled() {
    const char* v = NWII_CACHED_GETENV("NWIIU_ALPHA_TEST");
    return v != nullptr && v[0] != '\0' && v[0] != '0';
}

namespace {
std::atomic<int> g_alpha_fold_override{-1};
}
void latte_set_alpha_fold_for_test(int value) { g_alpha_fold_override = value; }
bool latte_alpha_fold_enabled() {
    const int o = g_alpha_fold_override.load();
    if (o >= 0) return o != 0;
    const char* v = NWII_CACHED_GETENV("NWIIU_ALPHA_FOLD");
    return v != nullptr && v[0] == '1';
}

bool latte_sample_c_enabled() {
    const char* v = std::getenv("NWIIU_TEX_SAMPLE_C");  // read each call (tests)
    return v != nullptr && v[0] != '\0' && v[0] != '0';
}

namespace {
std::atomic<int> g_discard_fragdepth_override{-1};
}

void latte_set_discard_fragdepth_for_test(int value) { g_discard_fragdepth_override = value; }

int latte_discard_fragdepth_mode() {
    static const int env_mode = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_DISCARD_FRAGDEPTH");
        if (v == nullptr || v[0] == '\0' || v[0] == '0') return 0;
        return v[0] == '2' ? 2 : 1;
    }();
    const int o = g_discard_fragdepth_override.load();
    return o >= 0 ? (o == 0 ? 0 : (o == 2 ? 2 : 1)) : env_mode;
}

bool latte_discard_fragdepth_enabled() { return latte_discard_fragdepth_mode() != 0; }

std::string latte_discard_fragdepth_declare(std::string glsl) {
    if (latte_discard_fragdepth_mode() != 2 ||
        glsl.find("  gl_FragDepth = gl_FragCoord.z;\n") == std::string::npos)
        return glsl;
    const auto at = glsl.find("void main() {\n");
    if (at == std::string::npos) return glsl;
    glsl.insert(at, "layout(depth_less) out float gl_FragDepth;\n");
    return glsl;
}

uint64_t latte_ps_program_hash(std::span<const uint8_t> ps_program) {
    uint64_t h = 14695981039346656037ull;  // FNV-1a 64 over the Latte PS bytes
    for (const uint8_t b : ps_program) h = (h ^ b) * 1099511628211ull;
    return h;
}

namespace {
std::mutex g_fragdepth_ps_mutex;
std::optional<std::string> g_fragdepth_ps_override;
}

void latte_set_discard_fragdepth_ps_for_test(const char* list) {
    std::lock_guard lock(g_fragdepth_ps_mutex);
    if (list == nullptr) g_fragdepth_ps_override.reset();
    else g_fragdepth_ps_override = list;
}

std::string latte_discard_fragdepth_ps_list() {
    {
        std::lock_guard lock(g_fragdepth_ps_mutex);
        if (g_fragdepth_ps_override) return *g_fragdepth_ps_override;
    }
    const char* v = NWII_CACHED_GETENV("NWIIU_DISCARD_FRAGDEPTH_PS");
    return v != nullptr ? v : "";
}

bool latte_discard_fragdepth_ps_selected(uint64_t ps_hash) {
    const std::string list = latte_discard_fragdepth_ps_list();
    if (list.empty()) return true;  // no list: every discarding PS
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(ps_hash));
    std::string lower;
    for (const char c : list) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ("," + lower + ",").find(std::string(",") + hex + ",") != std::string::npos;
}

std::string latte_discard_fragdepth_glsl(const std::string& body, bool alpha_test,
                                         uint64_t ps_hash) {
    if (!latte_discard_fragdepth_enabled()) return {};
    if (!latte_discard_fragdepth_ps_selected(ps_hash)) return {};
    const bool can_discard = alpha_test || body.find("discard") != std::string::npos;
    if (!can_discard || body.find("gl_FragDepth") != std::string::npos) return {};
    return "  gl_FragDepth = gl_FragCoord.z;\n";
}

namespace {
std::atomic<int> g_mul_nonieee_override{-1};
}

void latte_set_mul_nonieee_for_test(int value) { g_mul_nonieee_override = value; }

bool latte_mul_nonieee_enabled() {
    static const bool env_on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_MUL_NONIEEE");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    const int o = g_mul_nonieee_override.load();
    return o >= 0 ? o != 0 : env_on;
}

// NWIIU_MUL_NONIEEE_OPS=<hex> (default 7): bit0 MUL, bit1 MULADD(0x10-0x13), bit2 DOT4(0x50);
// bisect aid, only read when the gate is on.
unsigned latte_mul_nonieee_ops() {
    static const unsigned mask = [] {
        return static_cast<unsigned>(envparse::hex_mask(
            NWII_CACHED_GETENV("NWIIU_MUL_NONIEEE_OPS"), 7u, 7u));
    }();
    return mask;
}
bool latte_mul_nonieee_op(unsigned bit) {
    return latte_mul_nonieee_enabled() && (latte_mul_nonieee_ops() & bit) != 0;
}

namespace {
std::atomic<int> g_ps_debug_in_override{-2};
}

void latte_set_ps_debug_in_for_test(int value) { g_ps_debug_in_override = value; }

int latte_ps_debug_in() {
    static const int env_value = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_PS_DEBUG_IN");
        if (v == nullptr || v[0] < '0' || v[0] > '9') {
            return -1;
        }
        const long gpr = std::strtol(v, nullptr, 10);
        return gpr >= 0 && gpr < 128 ? static_cast<int>(gpr) : -1;
    }();
    const int o = g_ps_debug_in_override.load();
    return o >= -1 ? o : env_value;
}

std::string latte_ps_debug_in_glsl(int gpr) {
    return "  outColor0 = any(isnan(nwiiuDebugIn)) ? vec4(1.0, 0.0, 1.0, 1.0)"
           " : any(isinf(nwiiuDebugIn)) ? vec4(1.0, 1.0, 0.0, 1.0)"
           " : vec4(nwiiuDebugIn.xyz, 1.0);  // NWIIU_PS_DEBUG_IN=" +
           std::to_string(gpr) + "\n";
}

const char* latte_mul0_helper_text() {
    return "float latte_mul0(float a, float b) { return (a == 0.0 || b == 0.0)"
           " ? 0.0 : a * b; }\n";
}

namespace {
std::atomic<int> g_trig_turns_override{-1};
}

void latte_set_trig_turns_for_test(int value) { g_trig_turns_override = value; }

bool latte_trig_turns_enabled() {
    const int o = g_trig_turns_override.load();
    if (o >= 0) return o != 0;
    const char* v = NWII_CACHED_GETENV("NWIIU_LATTE_TRIG_TURNS");
    return v != nullptr && v[0] != '\0' && v[0] != '0';
}

std::string latte_trig_expression(bool sine, const std::string& operand) {
    const char* fn = sine ? "sin(" : "cos(";
    if (!latte_trig_turns_enabled()) {
        return fn + operand + ")";
    }
    return std::string(fn) + "(" + operand + ") / 0.1591549367)";
}

namespace {
std::atomic<int> g_pos_invariant_override{-1};
}

void latte_set_pos_invariant_for_test(int value) { g_pos_invariant_override = value; }

bool latte_pos_invariant_enabled() {
    static const bool on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_POS_INVARIANT");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    const int o = g_pos_invariant_override.load();
    return o >= 0 ? o != 0 : on;
}

bool latte_cube_enabled() {
    static const bool on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_CUBE");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}

std::atomic<int> g_tex_array_override{-1};

void latte_set_tex_array_for_test(int value) { g_tex_array_override = value; }

// wwhd3 NWIIU_EXEC_STACK_FIT: see latte_shader.h.
namespace {
std::atomic<int> g_exec_stack_fit_override{-1};
}
bool latte_exec_stack_fit_enabled() {
    const int o = g_exec_stack_fit_override.load();
    if (o >= 0) return o != 0;
    static const bool on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_EXEC_STACK_FIT");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}
void latte_set_exec_stack_fit_for_test(int value) { g_exec_stack_fit_override.store(value); }
uint32_t latte_exec_stack_size(uint32_t max_depth) {
    // Upstream 203ec86: always fitted (the gate only salts the cache keys).
    return latte_exec_stack_size_for(max_depth, true);
}

namespace {
std::atomic<int> g_rt_comp_map_override{-1};
}
bool latte_rt_comp_map_enabled() {
    const int o = g_rt_comp_map_override.load();
    if (o >= 0) return o != 0;
    static const bool on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_RT_COMP_MAP");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}
void latte_set_rt_comp_map_for_test(int value) { g_rt_comp_map_override.store(value); }
const char* latte_rt_comp_map_helper_text() {
    // selectors 0-3 = R G B A, 4 = 0, 5 = 1, anything else = 0 (the CPU
    // decode's component_map_reference); X in the top byte
    // No local array (dynamic indexing into one spills to memory on Apple
    // GPUs): a select chain per channel, and the identity word (every
    // CPU-decoded texture) skips it on a uniform branch.
    return "float latte_rsw_sel(vec4 t, uint s) {\n"
           "  return s == 0u ? t.x : s == 1u ? t.y : s == 2u ? t.z : s == 3u ? t.w"
           " : s == 5u ? 1.0 : 0.0;\n"
           "}\n"
           "vec4 latte_rsw(vec4 t, uint m) {\n"
           "  if (m == 0x00010203u) return t;\n"
           "  return vec4(latte_rsw_sel(t, (m >> 24) & 0xFFu), latte_rsw_sel(t, (m >> 16) & 0xFFu),\n"
           "              latte_rsw_sel(t, (m >> 8) & 0xFFu), latte_rsw_sel(t, m & 0xFFu));\n"
           "}\n";
}

bool latte_tex_array_enabled() {
    const int o = g_tex_array_override.load();
    if (o >= 0) return o != 0;
    static const bool on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_TEX_ARRAY");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}

bool latte_fetch4_enabled() {
    static const bool on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_FETCH4");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}

bool latte_shader_mask_enabled() {
    static const bool on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_SHADER_MASK");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}

void latte_color_slot_map(uint32_t cb_shader_mask, uint8_t slot[8]) {
    for (uint32_t i = 0; i < 8; ++i) {
        slot[i] = static_cast<uint8_t>(i);
    }
    uint32_t k = 0;
    for (uint32_t j = 0; j < 8 && cb_shader_mask != 0; ++j) {
        if (((cb_shader_mask >> (4 * j)) & 0xFu) != 0) {
            slot[k++] = static_cast<uint8_t>(j);
        }
    }
}

bool latte_spi_map_enabled() {
    static const bool on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_SPI_MAP");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}

void latte_vs_out_locations(std::span<const uint32_t> vs_regs, int32_t out[30]) {
    for (uint32_t j = 0; j < 30; ++j) {
        out[j] = -1;
    }
    if (vs_regs.size() < 14) {
        return;
    }
    const uint32_t words = std::min<uint32_t>(vs_regs[3], 10);
    bool used[30] = {};
    for (uint32_t j = 0; j < 30 && j / 4 < words; ++j) {
        const uint32_t id = (vs_regs[4 + j / 4] >> (8 * (j % 4))) & 0xFFu;
        if (id < 30 && !used[id]) {
            used[id] = true;
            out[j] = static_cast<int32_t>(id);
        }
    }
}

bool latte_export_burst_enabled() {
    static const bool on = [] {
        const char* v = NWII_CACHED_GETENV("NWIIU_EXPORT_BURST");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}

std::string latte_alpha_test_glsl() {
    // GX2 / SX_ALPHA_TEST_CONTROL compare funcs: 0 never 1 less 2 equal
    // 3 lequal 4 greater 5 notequal 6 gequal 7 always.
    return std::string(latte_alpha_fold_enabled() ? "  if (kLatteAlphaTest && at.x > 0.5) {\n"
                                                   : "  if (at.x > 0.5) {\n") +
           "    int f = int(at.x + 0.5) - 1; float aa = outColor0.a; float rf = at.y;\n"
           "    bool pass = (f == 7) || (f == 1 && aa < rf) || (f == 2 && aa == rf) ||\n"
           "                (f == 3 && aa <= rf) || (f == 4 && aa > rf) ||\n"
           "                (f == 5 && aa != rf) || (f == 6 && aa >= rf);\n"
           "    if (!pass) discard;\n"
           "  }\n";
}

uint32_t latte_ps_in_locations(std::span<const uint32_t> ps_regs, int32_t out[30],
                               uint32_t defaults[30]) {
    for (uint32_t i = 0; i < 30; ++i) {
        out[i] = -1;
        defaults[i] = 0;
    }
    if (ps_regs.size() < 5) {
        return 0;
    }
    const uint32_t n = std::min<uint32_t>({ps_regs[4], 30u,
                                           static_cast<uint32_t>(ps_regs.size() - 5)});
    bool used[30] = {};
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t word = ps_regs[5 + i];
        const uint32_t sem = word & 0xFFu;
        defaults[i] = (word >> 8) & 3u;
        if (sem < 30 && !used[sem]) {
            used[sem] = true;
            out[i] = static_cast<int32_t>(sem);
        }
    }
    return n;
}

LatteStage translate_pixel_stage(std::span<const uint8_t> ps_program,
                                 std::span<const uint32_t> ps_regs,
                                 uint32_t cube_mask) {
    LatteStage result;
    Emitter pixel_emitter("pixel", ps_program);
    if (latte_cube_enabled() || latte_tex_array_enabled()) {
        pixel_emitter.set_cube_mask(cube_mask);
    }
    if (latte_shader_mask_enabled() && ps_regs.size() > 37) {
        uint8_t slots[8];
        latte_color_slot_map(ps_regs[37], slots);
        pixel_emitter.set_color_slots(slots);
    }
    std::ostringstream pixel_body;
    pixel_emitter.emit(pixel_body);
    result.sampler_slots = pixel_emitter.samplers();
    result.uniform_blocks = pixel_emitter.uniform_blocks();
    result.fetch_blocks = pixel_emitter.fetch_blocks();

    std::ostringstream fragment;
    fragment << "#version 450\n";
    int32_t ps_loc[30];
    uint32_t ps_def[30];
    uint32_t ps_inputs = 30;
    const bool spi_map = latte_spi_map_enabled() && ps_regs.size() >= 5;
    if (spi_map) {
        ps_inputs = latte_ps_in_locations(ps_regs, ps_loc, ps_def);
    }
    for (uint32_t location = 0; location < 30; ++location) {
        if (!spi_map) {
            fragment << "layout(location=" << location << ") in vec4 v"
                     << location << ";\n";
        } else if (location < ps_inputs && ps_loc[location] >= 0) {
            fragment << "layout(location=" << ps_loc[location] << ") in vec4 v"
                     << location << ";\n";
        }
    }
    for (uint32_t location = 0; location < 8; ++location) {
        fragment << "layout(location=" << location << ") out vec4 outColor"
                 << location << ";\n";
    }
    fragment << "layout(std140, set=3, binding=0) uniform PsRegs { "
                "vec4 c[256]; vec4 b["
             << std::max<size_t>(1, result.uniform_blocks.size())
             << "]; ";
    for (size_t i = 0; i < result.fetch_blocks.size(); ++i) {
        fragment << "vec4 fb" << i << "[" << kLatteFetchBlockVectors << "]; ";
    }
    // pmvisual NWIIU_ALPHA_TEST: last vector `at` = (func+1 or 0 = off, ref).
    const bool alpha_test = latte_alpha_test_enabled();
    if (alpha_test) {
        fragment << "vec4 at; ";
    }
    // wwhd4 NWIIU_RT_COMP_MAP: one GX2 component-select word per pixel slot
    if (latte_rt_comp_map_enabled()) {
        fragment << "uvec4 rsw[" << (kLatteRtCompMapSlots / 4) << "]; ";
    }
    fragment << "};\n";
    if (alpha_test && latte_alpha_fold_enabled()) {
        // NWIIU_ALPHA_FOLD: the pipeline folds this to false for draws whose
        // alpha test is off, so those shaders carry no discard (Cemu compiles
        // the test only when it is enabled).
        fragment << "layout(constant_id = " << kLatteAlphaFoldSpecId
                 << ") const bool kLatteAlphaTest = true;\n";
    }
    for (size_t i = 0; i < result.sampler_slots.size(); ++i) {
        const uint32_t slot = result.sampler_slots[i];
        const bool array_on = latte_tex_array_enabled();
        const bool cube =
            (latte_cube_enabled() && slot < 32 &&
             ((latte_layer_cube_bits(cube_mask, array_on) >> slot) & 1u) != 0) ||
            (slot < 16 && ((latte_layer_array_bits(cube_mask, array_on) >> slot) & 1u) != 0);
        fragment << "layout(set=2, binding=" << i
                 << (cube ? ") uniform sampler2DArray tex"
                          : ") uniform sampler2D tex")
                 << result.sampler_slots[i] << ";\n";
    }
    fragment << kMulHiHelpers << (latte_mul_nonieee_enabled() ? latte_mul0_helper_text() : "")
             << (latte_rt_comp_map_enabled() ? latte_rt_comp_map_helper_text() : "")
             << "void main() {\n";
    if (NWII_CACHED_GETENV("NWIIU_GPU_DEBUG_SAMPLE") != nullptr &&
        !result.sampler_slots.empty()) {
        fragment << "  outColor0 = texelFetch(tex"
                 << result.sampler_slots.front() << ", ivec2(0), 0);\n";
    } else {
        fragment << "  vec4 R[128]; vec4 PV=vec4(0.0); float PS=0.0;\n"
                    "  vec4 AR=vec4(0.0);\n"
                    "  bool execActive=true, predicateState=false; "
                    "bool execStack["
                 << latte_exec_stack_size(pixel_emitter.max_exec_depth())
                 << "]; int execStackIndex=0;\n"
                    "  for (int i = 0; i < 128; ++i) R[i] = vec4(0.0);\n";
        for (uint32_t location = 0; location < ps_inputs; ++location) {
            if (!spi_map || ps_loc[location] >= 0) {
                fragment << "  R[" << location << "] = v" << location << ";\n";
            } else if (ps_def[location] != 0) {
                // DEFAULT_VAL: 1 = (0,0,0,1) 2 = (1,1,1,0) 3 = (1,1,1,1)
                fragment << "  R[" << location << "] = vec4("
                         << (ps_def[location] >= 2 ? "1.0, 1.0, 1.0" : "0.0, 0.0, 0.0")
                         << ", " << (ps_def[location] != 2 ? "1.0" : "0.0")
                         << ");\n";
            }
        }
        if (spi_map) {
            // SPI_PS_IN_CONTROL_1: FRONT_FACE_ENA bit 8, CHAN bits 9-10, ADDR
            // bits 12-16 -> R[addr].chan = gl_FrontFacing ? 1.0 : 0.0.
            // SPI_PS_IN_CONTROL_0: POSITION_ENA bit 8, ADDR bits 10-14 ->
            // R[addr] = gl_FragCoord (x, y, z, 1/w).
            static const char* kChan = "xyzw";
            if (ps_regs[2] & (1u << 8)) {
                fragment << "  R[" << ((ps_regs[2] >> 10) & 0x1Fu)
                         << "] = gl_FragCoord;\n";
            }
            if (ps_regs[3] & (1u << 8)) {
                fragment << "  R[" << ((ps_regs[3] >> 12) & 0x1Fu) << "]."
                         << kChan[(ps_regs[3] >> 9) & 3u]
                         << " = gl_FrontFacing ? 1.0 : 0.0;\n";
            }
        }
        const int debug_in = latte_ps_debug_in();
        if (debug_in >= 0) {
            fragment << "  vec4 nwiiuDebugIn = R[" << debug_in << "];\n";
        }
        // NWIIU_DISCARD_FRAGDEPTH: explicit depth for shaders that can discard
        fragment << latte_discard_fragdepth_glsl(
            pixel_body.str(),
            alpha_test && NWII_CACHED_GETENV("NWIIU_ALPHA_TEST")[0] != '2',
            latte_ps_program_hash(ps_program));
        fragment << pixel_body.str();
        if (alpha_test && NWII_CACHED_GETENV("NWIIU_ALPHA_TEST")[0] != '2') {
            // NWIIU_ALPHA_TEST=2: declare the uniform only (A/B diagnostic)
            fragment << latte_alpha_test_glsl();
        }
        if (NWII_CACHED_GETENV("NWIIU_GPU_DEBUG_SOLID") != nullptr ||
            NWII_CACHED_GETENV("NWIIU_GPU_DEBUG_FRAGMENT") != nullptr) {
            fragment << "  outColor0 = vec4(1.0,0.0,0.0,1.0);\n";
        }
        if (debug_in >= 0) {
            fragment << latte_ps_debug_in_glsl(debug_in);
        }
    }
    fragment << "}\n";
    result.glsl = latte_discard_fragdepth_declare(fragment.str());
    result.spirv = compile(result.glsl, shaderc_glsl_fragment_shader, "Latte pixel");
    return result;
}

LatteTranslation assemble_latte(LatteStage vertex, LatteStage pixel,
                                std::vector<LatteVertexInput> vertex_inputs) {
    LatteTranslation result;
    result.vertex_inputs = std::move(vertex_inputs);
    result.vertex_spirv = std::move(vertex.spirv);
    result.vs_sampler_slots = std::move(vertex.sampler_slots);
    result.vertex_uniform_blocks = std::move(vertex.uniform_blocks);
    result.vertex_fetch_blocks = std::move(vertex.fetch_blocks);
    result.vertex_glsl = std::move(vertex.glsl);
    result.fragment_spirv = std::move(pixel.spirv);
    result.ps_sampler_slots = std::move(pixel.sampler_slots);
    result.fragment_uniform_blocks = std::move(pixel.uniform_blocks);
    result.fragment_fetch_blocks = std::move(pixel.fetch_blocks);
    result.fragment_glsl = std::move(pixel.glsl);
    return result;
}

LatteTranslation translate_latte(const LatteShaderInput& input) {
    auto inputs = latte_vertex_inputs(input.fetch_program, input.vs_regs);
    LatteStage vertex = translate_vertex_stage(input.vs_program, input.vs_regs, inputs);
    LatteStage pixel = translate_pixel_stage(input.ps_program, input.ps_regs,
                                            input.ps_cube_mask);
    return assemble_latte(std::move(vertex), std::move(pixel), std::move(inputs));
}

} // namespace nwii::runtime
