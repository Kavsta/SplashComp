#include "runtime/dynamic_rpl.h"

#include "nwiiu/analyzer/target.h"

#include <algorithm>
#include <array>
#include <limits>
#include <set>
#include <stdexcept>
#include <system_error>

namespace nwii::runtime {
namespace {
using nwiiu::analyzer::RpxImage;
using nwiiu::analyzer::Section;
using nwiiu::analyzer::Symbol;

enum class SectionGroup { code, data, loader };

constexpr uint16_t kShnAbsolute = 0xFFF1;

uint32_t read_be32(std::span<const uint8_t> bytes, size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < 4) {
        throw std::runtime_error("RPL bounds error while reading u32");
    }
    return static_cast<uint32_t>(bytes[offset]) << 24 |
           static_cast<uint32_t>(bytes[offset + 1]) << 16 |
           static_cast<uint32_t>(bytes[offset + 2]) << 8 |
           static_cast<uint32_t>(bytes[offset + 3]);
}

void write_be16(std::vector<uint8_t>& bytes, size_t offset, uint16_t value) {
    if (offset > bytes.size() || bytes.size() - offset < 2) {
        throw std::runtime_error("RPL relocation write is out of bounds");
    }
    bytes[offset] = static_cast<uint8_t>(value >> 8);
    bytes[offset + 1] = static_cast<uint8_t>(value);
}

void write_be32(std::vector<uint8_t>& bytes, size_t offset, uint32_t value) {
    if (offset > bytes.size() || bytes.size() - offset < 4) {
        throw std::runtime_error("RPL relocation write is out of bounds");
    }
    bytes[offset] = static_cast<uint8_t>(value >> 24);
    bytes[offset + 1] = static_cast<uint8_t>(value >> 16);
    bytes[offset + 2] = static_cast<uint8_t>(value >> 8);
    bytes[offset + 3] = static_cast<uint8_t>(value);
}

uint64_t checked_end(uint32_t base, uint32_t size, const char* label) {
    const uint64_t end = static_cast<uint64_t>(base) + size;
    if (end > (uint64_t{1} << 32)) {
        throw std::runtime_error(std::string("RPL ") + label +
                                 " address range overflows guest space");
    }
    return end;
}

bool is_mapped_section(const Section& section) {
    return (section.flags & nwiiu::analyzer::kShfAlloc) != 0 &&
           section.decompressed_size != 0 &&
           (section.type == nwiiu::analyzer::kShtProgbits ||
            section.type == nwiiu::analyzer::kShtNobits ||
            section.type == nwiiu::analyzer::kShtRplImports ||
            section.type == nwiiu::analyzer::kShtRplExports);
}

SectionGroup section_group(const Section& section) {
    if (section.type == nwiiu::analyzer::kShtRplImports ||
        section.type == nwiiu::analyzer::kShtRplExports ||
        section.name == ".wut_load_bounds") {
        return SectionGroup::loader;
    }
    return section.executable() ? SectionGroup::code : SectionGroup::data;
}

std::string read_c_string(std::span<const uint8_t> bytes, size_t offset) {
    if (offset >= bytes.size()) {
        throw std::runtime_error("RPL export name offset is out of bounds");
    }
    auto first = bytes.begin() + static_cast<std::ptrdiff_t>(offset);
    const auto end = std::find(first, bytes.end(), uint8_t{0});
    if (end == bytes.end()) {
        throw std::runtime_error("RPL export name is not terminated");
    }
    if (first == end) {
        throw std::runtime_error("RPL export name is empty");
    }
    return {first, end};
}

struct SectionBases {
    std::vector<std::optional<uint32_t>> addresses;
    std::array<uint32_t, 3> minimums{};
    std::array<uint64_t, 3> maximum_ends{};
};

size_t group_index(SectionGroup group) {
    switch (group) {
    case SectionGroup::code: return 0;
    case SectionGroup::data: return 1;
    case SectionGroup::loader: return 2;
    }
    throw std::runtime_error("invalid RPL section group");
}

uint32_t group_base(const RplLoadLayout& layout, SectionGroup group) {
    switch (group) {
    case SectionGroup::code: return layout.code_base;
    case SectionGroup::data: return layout.data_base;
    case SectionGroup::loader: return layout.loader_base;
    }
    throw std::runtime_error("invalid RPL section group");
}

uint32_t group_limit(const RplLoadLayout& layout, SectionGroup group) {
    switch (group) {
    case SectionGroup::code: return layout.code_limit;
    case SectionGroup::data: return layout.data_limit;
    case SectionGroup::loader: return layout.loader_limit;
    }
    throw std::runtime_error("invalid RPL section group");
}

SectionBases plan_section_bases(const RpxImage& image,
                                const RplLoadLayout& layout) {
    SectionBases plan;
    plan.addresses.resize(image.sections.size());
    std::array<uint32_t, 3> minimums{};
    std::array<bool, 3> seen{};
    for (const Section& section : image.sections) {
        if (!is_mapped_section(section)) {
            continue;
        }
        if (section.index >= plan.addresses.size()) {
            throw std::runtime_error("RPL section index is out of bounds");
        }
        const size_t index = group_index(section_group(section));
        if (!seen[index] || section.address < minimums[index]) {
            minimums[index] = section.address;
            seen[index] = true;
        }
    }
    plan.minimums = minimums;

    for (const Section& section : image.sections) {
        if (!is_mapped_section(section)) {
            continue;
        }
        if (section.index >= plan.addresses.size()) {
            throw std::runtime_error("RPL section index is out of bounds");
        }
        const SectionGroup group = section_group(section);
        const size_t index = group_index(group);
        const uint32_t load_base = group_base(layout, group);
        if (!seen[index] || section.address < minimums[index]) {
            throw std::runtime_error("invalid RPL section base plan");
        }
        const uint64_t relative =
            static_cast<uint64_t>(section.address) - minimums[index];
        const uint64_t address = static_cast<uint64_t>(load_base) + relative;
        const uint64_t end = address + section.decompressed_size;
        if (address > std::numeric_limits<uint32_t>::max() ||
            end > (uint64_t{1} << 32)) {
            throw std::runtime_error("RPL mapped section overflows guest space");
        }
        if (section.decompressed_size > 0 &&
            !plan.addresses[section.index].has_value()) {
            plan.addresses[section.index] = static_cast<uint32_t>(address);
        } else if (plan.addresses[section.index].has_value()) {
            throw std::runtime_error("duplicate mapped RPL section index");
        }
        plan.maximum_ends[index] = std::max(plan.maximum_ends[index], end);

        const uint32_t limit = group_limit(layout, group);
        if (limit != 0 && end > limit) {
            throw std::runtime_error("RPL module exceeds its configured arena");
        }
    }

    for (size_t lhs = 0; lhs < 3; ++lhs) {
        if (plan.maximum_ends[lhs] == 0) {
            continue;
        }
        const uint64_t lhs_begin = group_base(
            layout, static_cast<SectionGroup>(lhs));
        for (size_t rhs = lhs + 1; rhs < 3; ++rhs) {
            if (plan.maximum_ends[rhs] == 0) {
                continue;
            }
            const uint64_t rhs_begin = group_base(
                layout, static_cast<SectionGroup>(rhs));
            if (lhs_begin < plan.maximum_ends[rhs] &&
                rhs_begin < plan.maximum_ends[lhs]) {
                throw std::runtime_error("RPL module arenas overlap");
            }
        }
    }

    for (size_t index = 0; index < 3; ++index) {
        if (plan.maximum_ends[index] == 0) {
            continue;
        }
        const uint64_t begin = group_base(
            layout, static_cast<SectionGroup>(index));
        for (const auto& [occupied_base, occupied_size] :
             layout.occupied_ranges) {
            if (occupied_size == 0) {
                continue;
            }
            const uint64_t occupied_end =
                checked_end(occupied_base, occupied_size, "occupied");
            if (begin < occupied_end && occupied_base < plan.maximum_ends[index]) {
                throw std::runtime_error(
                    "RPL mapped section overlaps an occupied guest range");
            }
        }
    }
    return plan;
}

uint32_t map_address(const RpxImage& image, const SectionBases& plan,
                     uint32_t section_index, uint32_t address) {
    if (section_index >= image.sections.size() ||
        !plan.addresses[section_index].has_value()) {
        throw std::runtime_error("RPL relocation target section is not mapped");
    }
    const Section& section = image.sections[section_index];
    if (address < section.address ||
        static_cast<uint64_t>(address) >
            static_cast<uint64_t>(section.address) + section.decompressed_size) {
        throw std::runtime_error("RPL relocation target is outside its section");
    }
    const uint64_t mapped =
        static_cast<uint64_t>(*plan.addresses[section_index]) +
        (static_cast<uint64_t>(address) - section.address);
    if (mapped > std::numeric_limits<uint32_t>::max()) {
        throw std::runtime_error("RPL relocation target overflows guest space");
    }
    return static_cast<uint32_t>(mapped);
}

uint32_t map_relocation_address(const RpxImage& image,
                                const SectionBases& plan,
                                uint32_t anchor_section_index,
                                uint32_t address) {
    if (anchor_section_index >= image.sections.size()) {
        throw std::runtime_error("RPL relocation target section is invalid");
    }
    const Section& anchor = image.sections[anchor_section_index];
    if (!is_mapped_section(anchor) ||
        anchor_section_index >= plan.addresses.size() ||
        !plan.addresses[anchor_section_index].has_value()) {
        throw std::runtime_error("RPL relocation target section is not mapped");
    }

    const uint64_t target = address;
    const uint64_t anchor_end =
        static_cast<uint64_t>(anchor.address) + anchor.decompressed_size;
    if (target >= anchor.address && target <= anchor_end) {
        return map_address(image, plan, anchor_section_index, address);
    }

    // Cafe section-anchor symbols such as $DATA and $TEXT commonly have
    // addends that point into a neighboring section of the same segment.
    // Resolve that final address through the section that actually owns it.
    const SectionGroup group = section_group(anchor);
    for (const Section& section : image.sections) {
        if (!is_mapped_section(section) || section_group(section) != group ||
            section.index >= plan.addresses.size() ||
            !plan.addresses[section.index].has_value()) {
            continue;
        }
        const uint64_t section_end =
            static_cast<uint64_t>(section.address) + section.decompressed_size;
        if (target >= section.address && target <= section_end) {
            return map_address(image, plan, section.index, address);
        }
    }

    throw std::runtime_error(
        "RPL relocation target is outside its mapped segment sections");
}

uint32_t map_group_address(const SectionBases& plan,
                           const RplLoadLayout& layout,
                           SectionGroup group, uint32_t address) {
    const size_t index = group_index(group);
    if (address < plan.minimums[index]) {
        throw std::runtime_error("RPL file-info SDA base precedes its arena");
    }
    const uint64_t mapped = static_cast<uint64_t>(group_base(layout, group)) +
                            (static_cast<uint64_t>(address) -
                             plan.minimums[index]);
    if (mapped > std::numeric_limits<uint32_t>::max()) {
        throw std::runtime_error("RPL file-info SDA base overflows guest space");
    }
    return static_cast<uint32_t>(mapped);
}

RplMappedSegment* find_segment(std::vector<RplMappedSegment>& segments,
                               uint32_t address, uint32_t width) {
    for (RplMappedSegment& segment : segments) {
        if (address < segment.address) {
            continue;
        }
        const uint64_t offset = static_cast<uint64_t>(address) - segment.address;
        if (offset <= segment.size &&
            static_cast<uint64_t>(offset) + width <= segment.size &&
            static_cast<uint64_t>(offset) + width <=
                segment.initial_data.size()) {
            return &segment;
        }
    }
    return nullptr;
}

void write_target(std::vector<RplMappedSegment>& segments, uint32_t address,
                  uint32_t width, uint32_t value) {
    RplMappedSegment* segment = find_segment(segments, address, width);
    if (segment == nullptr) {
        throw std::runtime_error("RPL relocation source has no initialized bytes");
    }
    const size_t offset = address - segment->address;
    if (width == 4) {
        write_be32(segment->initial_data, offset, value);
    } else if (width == 2) {
        write_be16(segment->initial_data, offset,
                   static_cast<uint16_t>(value));
    } else {
        throw std::runtime_error("invalid RPL relocation write width");
    }
}

uint32_t read_branch_instruction(const Section& section,
                                 uint32_t old_source_address) {
    if (old_source_address < section.address) {
        throw std::runtime_error("RPL branch source is outside its section");
    }
    const size_t offset = old_source_address - section.address;
    return read_be32(section.data, offset);
}

bool is_import_section(const Section& section) {
    return section.type == nwiiu::analyzer::kShtRplImports &&
           (section.name.starts_with(".fimport_") ||
            section.name.starts_with(".dimport_"));
}

struct ImportSymbolBinding {
    uint32_t slot{};
    std::string module;
    std::string symbol;
    bool function{};
    std::optional<uint32_t> guest_target;
};

std::optional<uint32_t> find_provider_export(const RplProviderMap& providers,
                                             const std::string& module,
                                             const std::string& symbol,
                                             bool function) {
    const auto provider = providers.find(module);
    if (provider == providers.end()) {
        return std::nullopt;
    }
    const auto& exports = function ? provider->second.functions
                                   : provider->second.data;
    const auto found = exports.find(symbol);
    if (found == exports.end()) {
        return std::nullopt;
    }
    return found->second;
}

uint32_t relocation_target(const RpxImage& image, const SectionBases& plan,
                           const nwiiu::analyzer::Relocation& relocation,
                           const std::map<uint32_t, ImportSymbolBinding>& imports) {
    if (relocation.symbol_index >= image.symbols.size() ||
        !relocation.target_address.has_value()) {
        throw std::runtime_error("RPL relocation has an invalid symbol or target");
    }
    const Symbol& symbol = image.symbols[relocation.symbol_index];
    if (symbol.section_index < image.sections.size() &&
        is_import_section(image.sections[symbol.section_index])) {
        const auto found = imports.find(symbol.value);
        if (found == imports.end()) {
            throw std::runtime_error("RPL import relocation has no import binding");
        }
        const uint32_t addend = *relocation.target_address - symbol.value;
        if (found->second.function) {
            return found->second.slot + addend;
        }
        if (!found->second.guest_target.has_value()) {
            throw std::runtime_error("unresolved RPL data import " +
                                     found->second.module + "::" +
                                     found->second.symbol);
        }
        return *found->second.guest_target + addend;
    }
    if (symbol.section_index == kShnAbsolute) {
        return *relocation.target_address;
    }
    if (symbol.section_index == 0 && symbol.value == 0) {
        const bool null_placeholder =
            symbol.name == "$UNDEF" && *relocation.target_address == 0;
        const bool unbound_weak = (symbol.info >> 4) == 2;
        if (null_placeholder || unbound_weak) {
            return *relocation.target_address;
        }
    }
    return map_relocation_address(image, plan, symbol.section_index,
                                  *relocation.target_address);
}

uint32_t aligned_next(uint64_t address) {
    constexpr uint64_t alignment = 0x1000;
    const uint64_t aligned = (address + alignment - 1) & ~(alignment - 1);
    if (aligned > std::numeric_limits<uint32_t>::max()) {
        throw std::runtime_error("RPL arena cursor overflows guest space");
    }
    return static_cast<uint32_t>(aligned);
}

} // namespace

std::filesystem::path resolve_rpl_path(
    const std::filesystem::path& code_directory,
    std::string_view module_name) {
    if (module_name.empty() || module_name.find('/') != std::string_view::npos ||
        module_name.find('\\') != std::string_view::npos) {
        throw std::runtime_error("invalid RPL module name");
    }
    std::string basename(module_name);
    if (basename.ends_with(".rpl")) {
        basename.resize(basename.size() - 4);
    }
    if (basename.empty() || basename == "." || basename == ".." ||
        basename.find("..") != std::string::npos ||
        basename.find_first_of(":*?\"<>|") != std::string::npos) {
        throw std::runtime_error("invalid RPL module name");
    }

    std::error_code error;
    const auto canonical_directory = std::filesystem::canonical(
        code_directory, error);
    if (error) {
        throw std::runtime_error("RPL code directory is unavailable");
    }
    const auto candidate = std::filesystem::canonical(
        canonical_directory / (basename + ".rpl"), error);
    if (error) {
        throw std::runtime_error("RPL module not found in code directory: " +
                                 basename + ".rpl");
    }
    if (candidate.parent_path() != canonical_directory) {
        throw std::runtime_error("RPL module path escaped code directory");
    }
    if (!std::filesystem::is_regular_file(candidate)) {
        throw std::runtime_error("RPL module path is not a regular file");
    }
    return candidate;
}

namespace {
RplExports parse_rpl_exports(
    const RpxImage& image, const SectionBases& plan,
    const std::map<uint32_t, ImportSymbolBinding>& imports) {
    RplExports exports;
    for (const Section& section : image.sections) {
        if (section.type != nwiiu::analyzer::kShtRplExports) {
            continue;
        }
        if (section.data.size() < 16 ||
            (section.name != ".fexports" && section.name != ".dexports")) {
            throw std::runtime_error("invalid RPL export table section");
        }
        const uint32_t count = read_be32(section.data, 0);
        const uint64_t entries_end = uint64_t{8} + uint64_t{count} * 8;
        if (entries_end > section.data.size()) {
            throw std::runtime_error("RPL export table exceeds its section");
        }
        auto& destination = section.name == ".fexports" ? exports.functions
                                                         : exports.data;
        for (uint32_t index = 0; index < count; ++index) {
            const size_t entry_offset = 8 + static_cast<size_t>(index) * 8;
            const uint32_t raw_address = read_be32(section.data, entry_offset);
            const uint32_t name_offset =
                read_be32(section.data, entry_offset + 4);
            if (name_offset < entries_end) {
                throw std::runtime_error("RPL export name precedes its name table");
            }
            const std::string name = read_c_string(section.data, name_offset);
            const uint64_t entry_address_64 =
                static_cast<uint64_t>(section.address) + entry_offset;
            if (entry_address_64 > std::numeric_limits<uint32_t>::max()) {
                throw std::runtime_error("RPL export entry address overflows");
            }
            const uint32_t entry_address =
                static_cast<uint32_t>(entry_address_64);
            const auto relocation = std::find_if(
                image.relocations.begin(), image.relocations.end(),
                [&section, entry_address](const auto& item) {
                    return item.source_section_index == section.index &&
                           item.source_address == entry_address;
                });
            uint32_t target;
            if (relocation != image.relocations.end()) {
                if (relocation->type != nwiiu::analyzer::kRppcAddr32) {
                    throw std::runtime_error("invalid RPL export relocation");
                }
                target = relocation_target(image, plan, *relocation, imports);
            } else {
                const auto* target_section = image.section_containing(raw_address);
                if (target_section == nullptr) {
                    throw std::runtime_error("RPL export is outside mapped sections");
                }
                target = map_address(image, plan, target_section->index, raw_address);
            }
            if (target == 0) {
                throw std::runtime_error("RPL export has no target address");
            }
            if (!destination.emplace(name, target).second) {
                throw std::runtime_error("duplicate RPL export name: " + name);
            }
        }
    }
    return exports;
}
} // namespace

RplLinkedModule link_rpl_image(const RpxImage& image,
                               std::string module_name,
                               const RplProviderMap& providers,
                               const RplLoadLayout& layout) {
    if (module_name.empty()) {
        throw std::runtime_error("RPL module name is empty");
    }
    const SectionBases plan = plan_section_bases(image, layout);
    RplLinkedModule linked;
    linked.name = std::move(module_name);
    const Section* entry_section = image.section_containing(image.entry_point);
    if (entry_section == nullptr) {
        throw std::runtime_error("RPL entry point is outside mapped sections");
    }
    linked.entry_point = map_address(image, plan, entry_section->index,
                                     image.entry_point);

    for (const Section& section : image.sections) {
        if (!is_mapped_section(section)) {
            continue;
        }
        if (!plan.addresses[section.index].has_value()) {
            throw std::runtime_error("RPL mapped section has no planned address");
        }
        const bool export_table =
            section.type == nwiiu::analyzer::kShtRplExports;
        const bool import_table =
            section.type == nwiiu::analyzer::kShtRplImports;
        const MemoryPermissions permissions{
            true,
            import_table || (section.flags & nwiiu::analyzer::kShfWrite) != 0,
            !export_table && (section.flags & nwiiu::analyzer::kShfExec) != 0};
        RplMappedSegment segment{
            *plan.addresses[section.index],
            section.decompressed_size,
            permissions,
            section.type == nwiiu::analyzer::kShtNobits
                ? std::vector<uint8_t>{}
                : section.data};
        if (section.type != nwiiu::analyzer::kShtNobits &&
            segment.initial_data.size() != section.decompressed_size) {
            throw std::runtime_error("RPL initial section data size mismatch");
        }
        linked.segments.push_back(std::move(segment));
    }

    std::map<uint32_t, ImportSymbolBinding> import_symbols;
    for (const auto& module : image.imports) {
        for (const uint32_t symbol_index : module.function_symbols) {
            if (symbol_index >= image.symbols.size()) {
                throw std::runtime_error("invalid RPL function import index");
            }
            const Symbol& symbol = image.symbols[symbol_index];
            if ((symbol.info & 0x0F) != 2) {
                continue;
            }
            if (symbol.section_index >= image.sections.size() ||
                !plan.addresses[symbol.section_index].has_value()) {
                throw std::runtime_error("RPL function import section is unmapped");
            }
            const uint32_t slot = map_address(image, plan,
                                              symbol.section_index,
                                              symbol.value);
            const auto target = find_provider_export(
                providers, module.name, symbol.name, true);
            ImportSymbolBinding binding{slot, module.name, symbol.name, true,
                                        target};
            if (!import_symbols.emplace(symbol.value, binding).second) {
                throw std::runtime_error("duplicate RPL function import slot");
            }
            linked.imports.push_back(
                {slot, module.name, symbol.name, true, target});
        }
        for (const uint32_t symbol_index : module.data_symbols) {
            if (symbol_index >= image.symbols.size()) {
                throw std::runtime_error("invalid RPL data import index");
            }
            const Symbol& symbol = image.symbols[symbol_index];
            if ((symbol.info & 0x0F) != 1) {
                continue;
            }
            if (symbol.section_index >= image.sections.size() ||
                !plan.addresses[symbol.section_index].has_value()) {
                throw std::runtime_error("RPL data import section is unmapped");
            }
            const uint32_t slot = map_address(image, plan,
                                              symbol.section_index,
                                              symbol.value);
            const auto target = find_provider_export(
                providers, module.name, symbol.name, false);
            ImportSymbolBinding binding{slot, module.name, symbol.name, false,
                                        target};
            if (!import_symbols.emplace(symbol.value, binding).second) {
                throw std::runtime_error("duplicate RPL data import slot");
            }
            linked.imports.push_back(
                {slot, module.name, symbol.name, false, target});
        }
    }

    for (const auto& [old_slot, binding] : import_symbols) {
        (void)old_slot;
        if (!binding.function && !binding.guest_target.has_value()) {
            throw std::runtime_error("unresolved RPL data import " +
                                     binding.module + "::" + binding.symbol);
        }
    }

    std::set<uint32_t> relocation_sources;
    for (const auto& relocation : image.relocations) {
        if (relocation.source_section_index >= image.sections.size()) {
            throw std::runtime_error("invalid RPL relocation source section");
        }
        const Section& source_section =
            image.sections[relocation.source_section_index];
        if (!is_mapped_section(source_section) ||
            !plan.addresses[source_section.index].has_value()) {
            throw std::runtime_error("RPL relocation source section is unmapped");
        }
        uint32_t width{};
        switch (relocation.type) {
        case nwiiu::analyzer::kRppcAddr32:
        case nwiiu::analyzer::kRppcRel24:
        case nwiiu::analyzer::kRppcRel14:
        case nwiiu::analyzer::kRppcEmbSda21:
            width = 4;
            break;
        case nwiiu::analyzer::kRppcAddr16Lo:
        case nwiiu::analyzer::kRppcAddr16Hi:
        case nwiiu::analyzer::kRppcAddr16Ha:
        case nwiiu::analyzer::kRppcRel16Lo:
        case nwiiu::analyzer::kRppcRel16Hi:
        case nwiiu::analyzer::kRppcRel16Ha:
            width = 2;
            break;
        default:
            throw std::runtime_error("unsupported PowerPC relocation: " +
                                     std::to_string(relocation.type));
        }
        if (relocation.source_address < source_section.address ||
            width > source_section.decompressed_size ||
            relocation.source_address - source_section.address >
                source_section.decompressed_size - width) {
            throw std::runtime_error("RPL relocation source is out of bounds");
        }
        if (!relocation_sources.insert(relocation.source_address).second) {
            throw std::runtime_error("duplicate RPL relocation source");
        }
        if (!relocation.target_address.has_value()) {
            throw std::runtime_error("RPL relocation has no target address");
        }

        const uint32_t source = map_address(image, plan,
                                            source_section.index,
                                            relocation.source_address);
        uint32_t target = relocation_target(image, plan, relocation,
                                            import_symbols);
        switch (relocation.type) {
        case nwiiu::analyzer::kRppcAddr32:
            write_target(linked.segments, source, 4, target);
            break;
        case nwiiu::analyzer::kRppcAddr16Lo:
            write_target(linked.segments, source, 2, target);
            break;
        case nwiiu::analyzer::kRppcAddr16Hi:
            write_target(linked.segments, source, 2, target >> 16);
            break;
        case nwiiu::analyzer::kRppcAddr16Ha:
            write_target(linked.segments, source, 2,
                         static_cast<uint32_t>(
                             (static_cast<uint64_t>(target) + 0x8000) >> 16));
            break;
        case nwiiu::analyzer::kRppcRel16Lo:
            write_target(linked.segments, source, 2, target - source);
            break;
        case nwiiu::analyzer::kRppcRel16Hi:
            write_target(linked.segments, source, 2, (target - source) >> 16);
            break;
        case nwiiu::analyzer::kRppcRel16Ha:
            write_target(linked.segments, source, 2,
                         ((target - source) + 0x8000U) >> 16);
            break;
        case nwiiu::analyzer::kRppcRel24: {
            if ((source & 3) != 0 || (target & 3) != 0) {
                throw std::runtime_error("RPL REL24 addresses must be aligned");
            }
            const uint32_t instruction =
                read_branch_instruction(source_section,
                                        relocation.source_address);
            if ((instruction >> 26) != 18) {
                throw std::runtime_error(
                    "RPL REL24 source is not a direct branch");
            }
            if (!linked.branch_overrides.emplace(source, target).second) {
                throw std::runtime_error("duplicate RPL REL24 override");
            }
            break;
        }
        case nwiiu::analyzer::kRppcRel14: {
            const uint32_t instruction = read_branch_instruction(
                source_section, relocation.source_address);
            const int64_t distance = static_cast<int64_t>(target) - source;
            if (((source | target) & 3u) != 0 || (instruction >> 26) != 16 ||
                (instruction & 2u) != 0 || distance < -0x8000 || distance > 0x7FFC) {
                throw std::runtime_error("invalid RPL REL14 branch");
            }
            if (!linked.branch_overrides.emplace(source, target).second) {
                throw std::runtime_error("duplicate RPL REL14 override");
            }
            break;
        }
        case nwiiu::analyzer::kRppcEmbSda21: {
            const Symbol& symbol = image.symbols.at(relocation.symbol_index);
            if (symbol.section_index >= image.sections.size()) {
                throw std::runtime_error("RPL SDA target section is invalid");
            }
            const Section& target_section = image.sections[symbol.section_index];
            uint32_t sda_base{};
            uint32_t register_index{};
            if (target_section.name == ".sdata" ||
                target_section.name == ".sbss") {
                sda_base = map_group_address(
                    plan, layout, SectionGroup::data,
                    image.file_info.has_value()
                        ? image.file_info->sda_base
                        : target_section.address);
                register_index = 13;
            } else if (target_section.name == ".sdata2") {
                sda_base = map_group_address(
                    plan, layout, SectionGroup::data,
                    image.file_info.has_value()
                        ? image.file_info->sda2_base
                        : target_section.address);
                register_index = 2;
            } else {
                throw std::runtime_error(
                    "unsupported RPL SDA21 target section: " +
                    target_section.name);
            }
            const int64_t displacement = static_cast<int64_t>(target) -
                                         static_cast<int64_t>(sda_base);
            if (displacement < -32768 || displacement > 32767) {
                throw std::runtime_error(
                    "RPL SDA21 displacement is outside signed 16-bit range");
            }
            RplMappedSegment* segment = find_segment(linked.segments, source, 4);
            if (segment == nullptr) {
                throw std::runtime_error("RPL SDA21 source has no initialized bytes");
            }
            const size_t offset = source - segment->address;
            const uint32_t instruction =
                read_be32(segment->initial_data, offset);
            const uint32_t patched =
                (instruction & 0xFFE00000U) | (register_index << 16) |
                static_cast<uint16_t>(static_cast<int16_t>(displacement));
            write_be32(segment->initial_data, offset, patched);
            break;
        }
        }
    }

    linked.exports = parse_rpl_exports(image, plan, import_symbols);

    linked.next_layout = layout;
    if (plan.maximum_ends[0] != 0) {
        linked.next_layout.code_base = aligned_next(plan.maximum_ends[0]);
    }
    if (plan.maximum_ends[1] != 0) {
        linked.next_layout.data_base = aligned_next(plan.maximum_ends[1]);
    }
    if (plan.maximum_ends[2] != 0) {
        linked.next_layout.loader_base = aligned_next(plan.maximum_ends[2]);
    }
    return linked;
}

RplLinkedModule load_rpl_module(const RplLoadRequest& request,
                                const RplProviderMap& providers) {
    const auto path = resolve_rpl_path(request.code_directory,
                                       request.module_name);
    const RpxImage image = nwiiu::analyzer::load_rpx(
        path, nwiiu::analyzer::kAnyTitle);
    return link_rpl_image(image, request.module_name, providers,
                          request.layout);
}

} // namespace nwii::runtime
