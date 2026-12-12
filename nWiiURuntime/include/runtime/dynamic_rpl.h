#pragma once

#include "nwiiu/analyzer/rpx.h"
#include "runtime/memory.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nwii::runtime {

struct RplExports {
    std::map<std::string, uint32_t, std::less<>> functions;
    std::map<std::string, uint32_t, std::less<>> data;
};

using RplProviderMap =
    std::map<std::string, RplExports, std::less<>>;

struct RplImportBinding {
    uint32_t slot_address{};
    std::string module;
    std::string symbol;
    bool function{};
    // Present for a guest-to-guest binding. Empty for an HLE import.
    std::optional<uint32_t> guest_target;
};

struct RplMappedSegment {
    uint32_t address{};
    uint32_t size{};
    MemoryPermissions permissions{};
    std::vector<uint8_t> initial_data;
};

struct RplLoadLayout {
    uint32_t code_base{};
    uint32_t code_limit{};
    uint32_t data_base{};
    uint32_t data_limit{};
    uint32_t loader_base{};
    uint32_t loader_limit{};
    std::vector<std::pair<uint32_t, uint32_t>> occupied_ranges;
};

struct RplLoadRequest {
    std::filesystem::path code_directory;
    std::string module_name;
    RplLoadLayout layout;
};

struct RplLinkedModule {
    std::string name;
    uint32_t entry_point{};
    std::vector<RplMappedSegment> segments;
    // REL24 sites route through Executor's PC override table when rebasing
    // moves a local/import target outside the instruction's +/-32 MiB range.
    std::map<uint32_t, uint32_t> branch_overrides;
    std::vector<RplImportBinding> imports;
    RplExports exports;
    RplLoadLayout next_layout;
};

std::filesystem::path resolve_rpl_path(
    const std::filesystem::path& code_directory,
    std::string_view module_name);

RplLinkedModule link_rpl_image(
    const nwiiu::analyzer::RpxImage& image,
    std::string module_name,
    const RplProviderMap& providers,
    const RplLoadLayout& layout);

RplLinkedModule load_rpl_module(const RplLoadRequest& request,
                                const RplProviderMap& providers);

} // namespace nwii::runtime
