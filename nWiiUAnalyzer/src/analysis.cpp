#include "nwiiu/analyzer/analysis.h"
#include "nwiiu/analyzer/ppc_instruction.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string_view>

namespace nwiiu::analyzer {
namespace {
const Section* code_section_containing(const RpxImage& image,
                                       uint32_t address) {
    if ((address & 3) != 0) {
        return nullptr;
    }
    for (const auto& section : image.sections) {
        if (!section.analyzable_code() || address < section.address) {
            continue;
        }
        const uint64_t offset =
            static_cast<uint64_t>(address) - section.address;
        if (offset + sizeof(uint32_t) <= section.data.size()) {
            return &section;
        }
    }
    return nullptr;
}

uint32_t read_instruction(const Section& section, uint32_t address) {
    const size_t offset = static_cast<size_t>(address - section.address);
    return static_cast<uint32_t>(section.data[offset]) << 24 |
           static_cast<uint32_t>(section.data[offset + 1]) << 16 |
           static_cast<uint32_t>(section.data[offset + 2]) << 8 |
           static_cast<uint32_t>(section.data[offset + 3]);
}

std::optional<uint32_t>
recover_jump_table_base(const std::array<uint32_t, 33>& instructions,
                        size_t instruction_count, size_t next_instruction) {
    if (instruction_count < 5) {
        return std::nullopt;
    }

    std::optional<uint32_t> table_register;
    bool found_load = false;
    std::optional<uint32_t> low;
    for (size_t scanned = 1; scanned < instruction_count; ++scanned) {
        const uint32_t word =
            instructions[(next_instruction + 32 - scanned) % 33];
        if (!table_register.has_value()) {
            if ((word & 0xFC1FFFFF) == 0x7C0903A6) {
                table_register = (word >> 21) & 0x1F;
            }
            continue;
        }

        const uint32_t reg = *table_register;
        if (!found_load) {
            if ((word & 0xFC0007FF) == 0x7C00002E &&
                ((word >> 21) & 0x1F) == reg &&
                ((word >> 16) & 0x1F) == reg) {
                found_load = true;
            }
            continue;
        }
        if (!low.has_value()) {
            if (word >> 26 == 14 && ((word >> 21) & 0x1F) == reg &&
                ((word >> 16) & 0x1F) == reg) {
                low = (word & 0x8000) != 0
                          ? (word & 0xFFFF) | 0xFFFF0000
                          : word & 0xFFFF;
            }
            continue;
        }

        if (word >> 26 == 15 && ((word >> 21) & 0x1F) == reg &&
            ((word >> 16) & 0x1F) == 0) {
            return ((word & 0xFFFF) << 16) + *low;
        }
    }
    return std::nullopt;
}

const Section* data_section_containing(const RpxImage& image,
                                       uint32_t address) {
    for (const auto& section : image.sections) {
        if ((section.flags & kShfAlloc) == 0 || section.executable() ||
            address < section.address) {
            continue;
        }
        const uint64_t offset =
            static_cast<uint64_t>(address) - section.address;
        if (offset < section.data.size()) {
            return &section;
        }
    }
    return nullptr;
}

// What a non-switch bctr branches through. A bctr that is not a jump table is
// almost always a tail call: the compiler ends a function with `mtctr rX;
// bctr` instead of `mtctr rX; bctrl; ...; blr` when the call is the last thing
// it does. On the Wii U toolchain (Twilight Princess HD, Wind Waker HD, Color
// Splash, 2026-12-07) more than 99 % of the bctrs that the jump-table matcher
// could not explain were exactly that: virtual calls (lwz r12,0(r3); lwz
// r0,N(r12)), pointer-to-member calls (lha/lha/add, then lwz rX,4(pmf) or a
// vtable slot), function pointers held in objects, globals or import data,
// function-pointer tables indexed by a state value, an argument, a call
// result, and the odd constant target. Their targets are function entries
// (every code address the image stores carries a relocation, so they are
// roots already) and the runtime dispatches a bctr by its CTR value like any
// bctrl. Only a value the walk cannot explain stays unresolved.
enum class GprEffect { none, writes, unknown };

// Whether `word` may write general-purpose register `reg`. `unknown` is the
// conservative answer for anything not listed; the walk then gives up.
GprEffect gpr_effect(uint32_t word, uint32_t reg) {
    const uint32_t opcode = word >> 26;
    const uint32_t rd = (word >> 21) & 0x1F;
    const uint32_t ra = (word >> 16) & 0x1F;
    const auto result = [](bool writes) {
        return writes ? GprEffect::writes : GprEffect::none;
    };
    switch (opcode) {
    case 7:  // mulli
    case 8:  // subfic
    case 12: // addic
    case 13: // addic.
    case 14: // addi
    case 15: // addis
    case 32: // lwz
    case 34: // lbz
    case 40: // lhz
    case 42: // lha
        return result(rd == reg);
    case 33: // lwzu
    case 35: // lbzu
    case 41: // lhzu
    case 43: // lhau
        return result(rd == reg || ra == reg);
    case 46: // lmw rD..r31
        return result(reg >= rd);
    case 20: // rlwimi
    case 21: // rlwinm
    case 23: // rlwnm
    case 24: // ori
    case 25: // oris
    case 26: // xori
    case 27: // xoris
    case 28: // andi.
    case 29: // andis.
    case 37: // stwu
    case 39: // stbu
    case 45: // sthu
    case 49: // lfsu
    case 51: // lfdu
    case 53: // stfsu
    case 55: // stfdu
    case 57: // psq_lu
    case 61: // psq_stu
        return result(ra == reg);
    case 3:  // twi
    case 10: // cmpli
    case 11: // cmpi
    case 16: // bc (calls are handled by the walk)
    case 18: // b
    case 19: // CR logic, bclr, bcctr
    case 36: // stw
    case 38: // stb
    case 44: // sth
    case 47: // stmw
    case 48: // lfs
    case 50: // lfd
    case 52: // stfs
    case 54: // stfd
    case 56: // psq_l
    case 59: // single-precision arithmetic
    case 60: // psq_st
    case 63: // double-precision arithmetic
        return GprEffect::none;
    case 4: {
        // Paired singles: only the indexed update forms touch a GPR.
        const uint32_t xo = (word >> 1) & 0x3F;
        return result((xo == 38 || xo == 39) && ra == reg); // psq_lux/stux
    }
    case 31:
        break;
    default:
        return GprEffect::unknown;
    }

    const uint32_t xo = (word >> 1) & 0x3FF;
    switch (xo) {
    case 19:  // mfcr
    case 20:  // lwarx
    case 23:  // lwzx
    case 83:  // mfmsr
    case 87:  // lbzx
    case 279: // lhzx
    case 339: // mfspr
    case 343: // lhax
    case 371: // mftb
    case 534: // lwbrx
    case 595: // mfsr
    case 659: // mfsrin
    case 790: // lhbrx
        return result(rd == reg);
    case 55:  // lwzux
    case 119: // lbzux
    case 311: // lhzux
    case 375: // lhaux
        return result(rd == reg || ra == reg);
    case 24:  // slw
    case 26:  // cntlzw
    case 28:  // and
    case 60:  // andc
    case 124: // nor
    case 183: // stwux
    case 247: // stbux
    case 284: // eqv
    case 316: // xor
    case 412: // orc
    case 439: // sthux
    case 444: // or
    case 476: // nand
    case 536: // srw
    case 567: // lfsux
    case 631: // lfdux
    case 695: // stfsux
    case 759: // stfdux
    case 792: // sraw
    case 824: // srawi
    case 922: // extsh
    case 954: // extsb
        return result(ra == reg);
    case 0:    // cmp
    case 4:    // tw
    case 32:   // cmpl
    case 54:   // dcbst
    case 86:   // dcbf
    case 144:  // mtcrf
    case 146:  // mtmsr
    case 150:  // stwcx.
    case 151:  // stwx
    case 210:  // mtsr
    case 215:  // stbx
    case 242:  // mtsrin
    case 246:  // dcbtst
    case 278:  // dcbt
    case 306:  // tlbie
    case 407:  // sthx
    case 467:  // mtspr
    case 470:  // dcbi
    case 512:  // mcrxr
    case 535:  // lfsx
    case 566:  // tlbsync
    case 598:  // sync
    case 599:  // lfdx
    case 662:  // stwbrx
    case 663:  // stfsx
    case 727:  // stfdx
    case 854:  // eieio
    case 918:  // sthbrx
    case 982:  // icbi
    case 983:  // stfiwx
    case 1014: // dcbz
        return GprEffect::none;
    default:
        break;
    }
    // XO-form arithmetic, with or without OE.
    switch (xo & 0x1FF) {
    case 8:   // subfc
    case 10:  // addc
    case 11:  // mulhwu
    case 40:  // subf
    case 75:  // mulhw
    case 104: // neg
    case 136: // subfe
    case 138: // adde
    case 200: // subfze
    case 202: // addze
    case 232: // subfme
    case 234: // addme
    case 235: // mullw
    case 266: // add
    case 459: // divwu
    case 491: // divw
        return result(rd == reg);
    default:
        return GprEffect::unknown;
    }
}

bool is_call(uint32_t word) {
    const PpcInstruction instruction{word};
    return instruction.link() &&
           (instruction.is_direct_branch() || instruction.is_branch_to_lr() ||
            instruction.is_branch_to_ctr());
}

// False for an instruction after which execution never reaches the next
// word: an unconditional jump, return or bctr, and rfi.
bool falls_through(uint32_t word) {
    const PpcInstruction instruction{word};
    if (instruction.link()) {
        return true;
    }
    if (instruction.opcode() == 18) {
        return false;
    }
    if (instruction.opcode() == 16 || instruction.is_branch_to_lr() ||
        instruction.is_branch_to_ctr()) {
        return instruction.branch_option_is_conditional();
    }
    return !(instruction.opcode() == 19 &&
             instruction.extended_opcode() == 50); // rfi
}

constexpr uint32_t kCtrScanLimit = 48;
constexpr uint32_t kValueDepthLimit = 4;

// One step back along the path that reaches `cursor`: the word before it
// when that falls through, else the single direct branch that jumps to
// `cursor` (a block entered only by a jump, such as the second arm of
// `mtctr r0; beq 1f; li r4,1; bctr; 1: li r4,0; bctr`). `lost` when that
// branch is not unique within the scan window; the walk then gives up.
enum class Step { ok, start, lost };

Step step_back(const Section& section, uint32_t start, uint32_t& cursor) {
    if (cursor <= start) {
        return Step::start;
    }
    const uint32_t previous = cursor - sizeof(uint32_t);
    if (falls_through(read_instruction(section, previous))) {
        cursor = previous;
        return Step::ok;
    }
    constexpr uint32_t window = kCtrScanLimit * sizeof(uint32_t);
    const uint32_t low = cursor - start > window ? cursor - window : start;
    const uint64_t section_end =
        static_cast<uint64_t>(section.address) + section.data.size();
    const uint64_t high =
        std::min<uint64_t>(section_end, static_cast<uint64_t>(cursor) + window);
    std::optional<uint32_t> source;
    for (uint32_t at = low; at + sizeof(uint32_t) <= high;
         at += sizeof(uint32_t)) {
        const PpcInstruction instruction{read_instruction(section, at)};
        if (!instruction.is_direct_branch() || instruction.link() ||
            instruction.absolute_address() ||
            instruction.branch_target(at) != cursor) {
            continue;
        }
        if (source.has_value()) {
            return Step::lost;
        }
        source = at;
    }
    if (!source.has_value()) {
        return Step::lost;
    }
    cursor = *source;
    return Step::ok;
}

// The instruction that last wrote `reg` before `from`, found by walking back
// along one path to it (step_back), so the value seen at `from` is the one
// that instruction produced.
struct RegisterDef {
    enum class Kind { found, live_in, call, unknown };
    Kind kind{Kind::unknown};
    uint32_t address{};
};

RegisterDef find_register_def(const Section& section, uint32_t start,
                              uint32_t from, uint32_t reg) {
    uint32_t cursor = from;
    for (uint32_t steps = 0; steps < kCtrScanLimit; ++steps) {
        const Step step = step_back(section, start, cursor);
        if (step == Step::start) {
            return {RegisterDef::Kind::live_in, start};
        }
        if (step == Step::lost) {
            return {};
        }
        const uint32_t word = read_instruction(section, cursor);
        if (is_call(word)) {
            // r0 and r3..r12 do not survive a call; r3/r4 carry its result.
            if (reg == 0 || (reg >= 3 && reg <= 12)) {
                return {RegisterDef::Kind::call, cursor};
            }
            continue;
        }
        switch (gpr_effect(word, reg)) {
        case GprEffect::none:
            continue;
        case GprEffect::writes:
            return {RegisterDef::Kind::found, cursor};
        case GprEffect::unknown:
            return {};
        }
    }
    return {};
}

// The value `reg` holds at `from` when it is an address constant built from
// immediates (lis/addi, lis/addic, lis/ori, li, mr of such).
std::optional<uint32_t> constant_value(const Section& section, uint32_t start,
                                       uint32_t from, uint32_t reg,
                                       uint32_t depth = 0) {
    if (depth >= kValueDepthLimit) {
        return std::nullopt;
    }
    const RegisterDef def = find_register_def(section, start, from, reg);
    if (def.kind != RegisterDef::Kind::found) {
        return std::nullopt;
    }
    const PpcInstruction instruction{read_instruction(section, def.address)};
    const auto source = [&](uint32_t source_reg) {
        return constant_value(section, start, def.address, source_reg,
                              depth + 1);
    };
    const uint32_t simm = static_cast<uint32_t>(instruction.simm());
    switch (instruction.opcode()) {
    case 14: // addi / li
    case 15: // addis / lis
    {
        const uint32_t immediate =
            instruction.opcode() == 15 ? instruction.uimm() << 16 : simm;
        if (instruction.ra() == 0) {
            return immediate;
        }
        const auto base = source(instruction.ra());
        return base ? std::optional<uint32_t>{*base + immediate}
                    : std::nullopt;
    }
    case 12: // addic: rA = 0 names r0 here, not the literal zero
    case 13: {
        const auto base = source(instruction.ra());
        return base ? std::optional<uint32_t>{*base + simm} : std::nullopt;
    }
    case 24: // ori
    case 25: // oris
    {
        const uint32_t immediate = instruction.opcode() == 25
                                       ? instruction.uimm() << 16
                                       : instruction.uimm();
        const auto base = source(instruction.rs());
        return base ? std::optional<uint32_t>{*base | immediate}
                    : std::nullopt;
    }
    case 31:
        if (instruction.extended_opcode() == 444 &&
            instruction.rs() == instruction.rb()) { // mr
            return source(instruction.rs());
        }
        return std::nullopt;
    default:
        return std::nullopt;
    }
}

struct CtrSource {
    enum class Kind {
        unknown,
        memory,      // loaded from memory (object, vtable, global, import)
        argument,    // live into the function in r3..r10
        call_result, // returned by a call
        constant,    // value = branch target
        table,       // indexed load from a constant base; value = base
    };
    Kind kind{Kind::unknown};
    uint32_t value{};
};

// Finds the `mtctr` feeding the bcctr at `address` and classifies the value
// it moves. Everything is read along one path (step_back) inside the
// function's own interval, from `start` up to `address`.
CtrSource ctr_source(const Section& section, uint32_t start,
                     uint32_t address) {
    uint32_t cursor = address;
    std::optional<uint32_t> reg;
    for (uint32_t steps = 0; steps < kCtrScanLimit; ++steps) {
        if (step_back(section, start, cursor) != Step::ok) {
            return {};
        }
        const uint32_t word = read_instruction(section, cursor);
        const PpcInstruction instruction{word};
        // A call clobbers CTR; a decrementing bc changes it.
        if (is_call(word) ||
            (instruction.opcode() == 16 && (instruction.bo() & 0x04) == 0)) {
            return {};
        }
        if ((word & 0xFC1FFFFF) == 0x7C0903A6) { // mtctr rS
            reg = instruction.rs();
            break;
        }
    }
    if (!reg.has_value()) {
        return {};
    }

    for (uint32_t hops = 0; hops < kValueDepthLimit; ++hops) {
        const RegisterDef def =
            find_register_def(section, start, cursor, *reg);
        if (def.kind == RegisterDef::Kind::live_in) {
            return *reg >= 3 && *reg <= 10
                       ? CtrSource{CtrSource::Kind::argument, 0}
                       : CtrSource{};
        }
        if (def.kind == RegisterDef::Kind::call) {
            return *reg == 3 || *reg == 4
                       ? CtrSource{CtrSource::Kind::call_result, 0}
                       : CtrSource{};
        }
        if (def.kind != RegisterDef::Kind::found) {
            return {};
        }
        const PpcInstruction instruction{
            read_instruction(section, def.address)};
        const uint32_t opcode = instruction.opcode();
        if ((opcode == 32 || opcode == 33) && instruction.rt() == *reg) {
            return {CtrSource::Kind::memory, 0}; // lwz / lwzu
        }
        if (opcode == 31) {
            const uint32_t xo = instruction.extended_opcode();
            if ((xo == 23 || xo == 55) && instruction.rt() == *reg) {
                // lwzx / lwzux: a table when one operand is a constant base.
                if (instruction.ra() != 0) {
                    for (const uint32_t operand :
                         {instruction.ra(), instruction.rb()}) {
                        if (const auto base = constant_value(
                                section, start, def.address, operand)) {
                            return {CtrSource::Kind::table, *base};
                        }
                    }
                }
                return {CtrSource::Kind::memory, 0};
            }
            if (xo == 444 && instruction.rs() == instruction.rb()) { // mr
                reg = instruction.rs();
                cursor = def.address;
                continue;
            }
            return {};
        }
        if (opcode == 12 || opcode == 13 || opcode == 14 || opcode == 15 ||
            opcode == 24 || opcode == 25) {
            if (const auto target =
                    constant_value(section, start, cursor, *reg)) {
                return {CtrSource::Kind::constant, *target};
            }
        }
        return {};
    }
    return {};
}
}

Analysis analyze(const RpxImage& image) {
    Analysis analysis;
    std::map<uint32_t, uint32_t> branch_targets;
    for (const auto& relocation : image.relocations) {
        if ((relocation.type == kRppcRel24 || relocation.type == kRppcRel14) &&
            relocation.target_address.has_value()) {
            branch_targets.emplace(relocation.source_address,
                                   *relocation.target_address);
        }
    }
    std::map<uint32_t, std::set<std::string>> root_reasons;
    std::set<uint32_t> pending_roots;
    const auto add_root = [&](uint32_t address, std::string_view reason) {
        if (code_section_containing(image, address) == nullptr) {
            return false;
        }
        root_reasons[address].emplace(reason);
        const auto existing = analysis.functions.find(address);
        if (existing == analysis.functions.end()) {
            pending_roots.insert(address);
        } else {
            existing->second.discovery_reasons.emplace(reason);
        }
        return true;
    };

    add_root(image.entry_point, "entry_point");
    for (const auto& relocation : image.relocations) {
        if (relocation.target_address.has_value()) {
            add_root(*relocation.target_address, "relocation");
        }
    }

    size_t roots_before_pass;
    do {
        roots_before_pass = root_reasons.size();
        analysis.functions.clear();
        analysis.unresolved.clear();
        pending_roots.clear();
        for (const auto& root : root_reasons) {
            pending_roots.insert(root.first);
        }

        while (!pending_roots.empty()) {
            const uint32_t start = *pending_roots.begin();
            pending_roots.erase(pending_roots.begin());
            if (analysis.functions.contains(start)) {
                continue;
            }

            Function function;
            function.start = start;
            const Section* function_section =
                code_section_containing(image, start);
            uint64_t interval_end =
                static_cast<uint64_t>(function_section->address) +
                function_section->data.size();
            for (auto next = root_reasons.upper_bound(start);
                 next != root_reasons.end(); ++next) {
                if (code_section_containing(image, next->first) ==
                    function_section) {
                    interval_end = next->first;
                    break;
                }
            }
            const auto owns_address = [&](uint32_t address) {
                return address >= start &&
                       static_cast<uint64_t>(address) < interval_end &&
                       code_section_containing(image, address) ==
                           function_section;
            };
            std::set<uint32_t> blocks{start};
            std::set<uint32_t> decoded;
            while (!blocks.empty()) {
                uint32_t address = *blocks.begin();
                blocks.erase(blocks.begin());
                std::array<uint32_t, 33> block_instructions{};
                size_t instruction_count = 0;
                size_t next_instruction = 0;
                while (true) {
                    if (!owns_address(address) || decoded.contains(address)) {
                        break;
                    }

                    decoded.insert(address);
                    const uint32_t word =
                        read_instruction(*function_section, address);
                    block_instructions[next_instruction] = word;
                    next_instruction = (next_instruction + 1) % 33;
                    instruction_count =
                        std::min(instruction_count + 1,
                                 block_instructions.size());
                    const PpcInstruction instruction{word};
                    const uint32_t fallthrough = address + sizeof(uint32_t);

                    if (instruction.is_direct_branch()) {
                        const auto relocation_target =
                            branch_targets.find(address);
                        const bool resolved_relocation =
                            relocation_target != branch_targets.end();
                        const uint32_t target =
                            resolved_relocation
                                ? relocation_target->second
                                : instruction.branch_target(address);
                        if (instruction.link()) {
                            if (add_root(target, "direct_call") ||
                                resolved_relocation) {
                                function.callees.insert(target);
                            } else {
                                analysis.unresolved.push_back(
                                    {address, "function_boundary",
                                     "direct branch target outside root-owned "
                                     "interval"});
                            }
                            address = fallthrough;
                            continue;
                        }

                        if (instruction.opcode() == 16 &&
                            instruction.branch_option_is_conditional() &&
                            owns_address(fallthrough)) {
                            blocks.insert(fallthrough);
                        }
                        if (owns_address(target)) {
                            blocks.insert(target);
                        } else if (root_reasons.contains(target) ||
                                   resolved_relocation) {
                            function.callees.insert(target);
                        } else if (add_root(target, "direct_branch")) {
                            // A branch target is a statically known entry
                            // point even when it lands outside this function's
                            // interval, which is routine for the EABI register
                            // save/restore helpers that are entered at many
                            // different offsets. Dropping it left the address
                            // unrecompiled and the host had to take the call.
                            function.callees.insert(target);
                        } else {
                            analysis.unresolved.push_back(
                                {address, "function_boundary",
                                 "direct branch target outside root-owned "
                                 "interval"});
                        }
                        break;
                    }

                    if (instruction.is_branch_to_lr()) {
                        function.dynamic_transfers.push_back(
                            {address,
                             instruction.link() ? "indirect_call" : "return"});
                        if (instruction.link() ||
                            instruction.branch_option_is_conditional()) {
                            address = fallthrough;
                            continue;
                        }
                        break;
                    }

                    if (instruction.is_branch_to_ctr()) {
                        if (instruction.link()) {
                            function.dynamic_transfers.push_back(
                                {address, "indirect_call"});
                            address = fallthrough;
                            continue;
                        }
                        if (instruction.branch_option_is_conditional() &&
                            owns_address(fallthrough)) {
                            blocks.insert(fallthrough);
                        }
                        // Inline branch table: the compiler emits the table
                        // directly after the bctr as a run of unconditional
                        // branches, one per case. Each entry is reachable only
                        // through the bctr, so nothing points at it statically
                        // and it would otherwise be left unrecompiled.
                        {
                            uint32_t entry = fallthrough;
                            uint32_t recovered = 0;
                            while (true) {
                                const auto* entry_section =
                                    code_section_containing(image, entry);
                                if (entry_section == nullptr) {
                                    break;
                                }
                                const uint64_t entry_offset =
                                    static_cast<uint64_t>(entry) -
                                    entry_section->address;
                                if (entry_offset + sizeof(uint32_t) >
                                    entry_section->data.size()) {
                                    break;
                                }
                                const PpcInstruction candidate{
                                    read_instruction(*entry_section, entry)};
                                if (candidate.opcode() != 18 ||
                                    candidate.link()) {
                                    break;
                                }
                                add_root(entry, "branch_table");
                                function.jump_table_targets.insert(entry);
                                entry += sizeof(uint32_t);
                                ++recovered;
                            }
                            if (recovered != 0) {
                                break;
                            }
                        }
                        // A table of absolute code addresses at `base` whose
                        // entries are this function's own blocks.
                        const auto walk_jump_table = [&](uint32_t base) {
                            const Section* table_section =
                                data_section_containing(image, base);
                            if (table_section == nullptr) {
                                analysis.unresolved.push_back(
                                    {address, "indirect_branch",
                                     "jump table data out of bounds"});
                                return;
                            }

                            const size_t table_offset = static_cast<size_t>(
                                base - table_section->address);
                            bool found_target = false;
                            bool boundary_target = false;
                            std::string_view failure =
                                "jump table entry limit reached";
                            for (size_t entry = 0; entry < 4096; ++entry) {
                                const size_t offset = table_offset + entry * 4;
                                if (offset + sizeof(uint32_t) >
                                    table_section->data.size()) {
                                    failure = "jump table data out of bounds";
                                    break;
                                }
                                const uint32_t target =
                                    read_instruction(*table_section,
                                                     static_cast<uint32_t>(
                                                         table_section->address +
                                                         offset));
                                if (code_section_containing(image, target) ==
                                    nullptr) {
                                    failure =
                                        found_target
                                            ? std::string_view{}
                                            : "jump table first entry is not "
                                              "an aligned executable address";
                                    break;
                                }

                                if (!owns_address(target)) {
                                    boundary_target = true;
                                    failure = {};
                                    break;
                                }
                                found_target = true;
                                function.jump_table_targets.insert(target);
                                blocks.insert(target);
                            }
                            if (found_target) {
                                function.dynamic_transfers.push_back(
                                    {address, "jump_table"});
                            }
                            if (!failure.empty()) {
                                analysis.unresolved.push_back(
                                    {address, "indirect_branch",
                                     std::string(failure)});
                            } else if (boundary_target) {
                                analysis.unresolved.push_back(
                                    {address, "function_boundary",
                                     "jump table target outside root-owned "
                                     "interval"});
                            }
                        };

                        const auto table_base =
                            recover_jump_table_base(
                                block_instructions, instruction_count,
                                next_instruction);
                        if (table_base.has_value()) {
                            walk_jump_table(*table_base);
                            break;
                        }

                        const CtrSource source =
                            ctr_source(*function_section, start, address);
                        if (source.kind == CtrSource::Kind::table) {
                            // Any indexed form of the switch the matcher
                            // above knows (lwzx rD != rA, base in either
                            // operand, lis/addic): a jump table when the
                            // first entry is one of this function's blocks.
                            // Otherwise it is a table of function entries,
                            // or one filled at run time.
                            const Section* table_section =
                                data_section_containing(image, source.value);
                            if (table_section != nullptr &&
                                static_cast<uint64_t>(source.value) -
                                        table_section->address +
                                        sizeof(uint32_t) <=
                                    table_section->data.size()) {
                                const uint32_t first = read_instruction(
                                    *table_section, source.value);
                                if (code_section_containing(image, first) !=
                                        nullptr &&
                                    owns_address(first)) {
                                    walk_jump_table(source.value);
                                    break;
                                }
                            }
                        }
                        if (source.kind == CtrSource::Kind::unknown) {
                            analysis.unresolved.push_back(
                                {address, "indirect_branch",
                                 "jump table base not recovered"});
                            break;
                        }
                        if (source.kind == CtrSource::Kind::constant &&
                            add_root(source.value, "ctr_constant")) {
                            function.callees.insert(source.value);
                        }
                        function.dynamic_transfers.push_back(
                            {address, "indirect_tail_call"});
                        break;
                    }

                    address = fallthrough;
                }
            }

            std::set<uint32_t> boundaries{start};
            uint32_t previous_address = 0;
            bool has_previous = false;
            for (const uint32_t address : decoded) {
                if (has_previous &&
                    address != previous_address + sizeof(uint32_t)) {
                    boundaries.insert(address);
                }

                const PpcInstruction instruction{
                    read_instruction(*function_section, address)};
                const uint32_t fallthrough = address + sizeof(uint32_t);
                if (instruction.is_direct_branch()) {
                    const auto relocation_target =
                        branch_targets.find(address);
                    const uint32_t target =
                        relocation_target != branch_targets.end()
                            ? relocation_target->second
                            : instruction.branch_target(address);
                    if (decoded.contains(target)) {
                        boundaries.insert(target);
                    }
                    if ((instruction.link() ||
                         (instruction.opcode() == 16 &&
                          instruction.branch_option_is_conditional())) &&
                        decoded.contains(fallthrough)) {
                        boundaries.insert(fallthrough);
                    }
                } else if ((instruction.is_branch_to_lr() ||
                            instruction.is_branch_to_ctr()) &&
                           (instruction.link() ||
                            instruction.branch_option_is_conditional()) &&
                           decoded.contains(fallthrough)) {
                    boundaries.insert(fallthrough);
                }
                previous_address = address;
                has_previous = true;
            }
            for (const uint32_t target : function.jump_table_targets) {
                if (decoded.contains(target)) {
                    boundaries.insert(target);
                }
            }

            uint32_t block_start = 0;
            uint32_t block_instruction_count = 0;
            uint32_t covered_instruction_count = 0;
            previous_address = 0;
            const auto finish_block = [&](uint32_t end) {
                assert(block_instruction_count != 0);
                assert((block_start & 3) == 0 && (end & 3) == 0);
                assert(block_instruction_count ==
                       (end - block_start) / sizeof(uint32_t));
                function.basic_blocks.push_back(
                    {block_start, end, block_instruction_count});
                covered_instruction_count += block_instruction_count;
                block_instruction_count = 0;
            };
            for (const uint32_t address : decoded) {
                if (block_instruction_count != 0 &&
                    (address != previous_address + sizeof(uint32_t) ||
                     boundaries.contains(address))) {
                    finish_block(previous_address + sizeof(uint32_t));
                }
                if (block_instruction_count == 0) {
                    block_start = address;
                }
                ++block_instruction_count;

                const PpcInstruction instruction{
                    read_instruction(*function_section, address)};
                if (instruction.is_direct_branch() ||
                    instruction.is_branch_to_lr() ||
                    instruction.is_branch_to_ctr()) {
                    finish_block(address + sizeof(uint32_t));
                }
                previous_address = address;
            }
            if (block_instruction_count != 0) {
                finish_block(previous_address + sizeof(uint32_t));
            }
            assert(covered_instruction_count == decoded.size());

            function.discovery_reasons = root_reasons[start];
            function.instruction_count = static_cast<uint32_t>(decoded.size());
            function.end = decoded.empty() ? start : *decoded.rbegin() + 4;
            std::sort(
                function.dynamic_transfers.begin(),
                function.dynamic_transfers.end(),
                [](const DynamicTransfer& left, const DynamicTransfer& right) {
                    return left.address < right.address ||
                           (left.address == right.address &&
                            left.kind < right.kind);
                });
            analysis.functions.emplace(start, std::move(function));
        }
    } while (root_reasons.size() != roots_before_pass);

    for (auto& [caller_address, caller] : analysis.functions) {
        for (const uint32_t callee_address : caller.callees) {
            const auto callee = analysis.functions.find(callee_address);
            if (callee != analysis.functions.end()) {
                callee->second.callers.insert(caller_address);
            }
        }
    }
    std::sort(analysis.unresolved.begin(), analysis.unresolved.end(),
              [](const Unresolved& left, const Unresolved& right) {
                  if (left.address != right.address) {
                      return left.address < right.address;
                  }
                  if (left.category != right.category) {
                      return left.category < right.category;
                  }
                  return left.reason < right.reason;
              });
    return analysis;
}
}
