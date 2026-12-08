#include "nwiiu/recomp/recompile_cli.h"

#include "nwiiu/analyzer/analysis.h"
#include "nwiiu/analyzer/rpx.h"
#include "nwiiu/recomp/project_generator.h"
#include "nwiiu/recomp/shader_container.h"
#include "nwiiu/recomp/shader_corpus.h"
#include "nwiiu/recomp/shader_identity.h"

#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <iomanip>
#include <locale>
#include <ostream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace nwiiu::recomp {
namespace {
// --only-functions: one guest address per line (hex, optional 0x), the first
// token of the line; blank lines and '#' comments are skipped. An
// NWIIU_EXEC_PROFILE file ("PC COUNT" lines) is accepted as it is.
std::set<uint32_t> read_address_list(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("cannot read --only-functions file: " + path.string());
    }
    std::set<uint32_t> addresses;
    std::string line;
    size_t number = 0;
    while (std::getline(input, line)) {
        ++number;
        const size_t first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos || line[first] == '#') {
            continue;
        }
        const size_t end = line.find_first_of(" \t\r#", first);
        const std::string token = line.substr(first, end == std::string::npos ? std::string::npos : end - first);
        size_t used = 0;
        unsigned long value = 0;
        try {
            value = std::stoul(token, &used, 16);
        } catch (const std::exception&) {
            used = 0;
        }
        if (used != token.size() || value > 0xFFFFFFFFul) {
            throw std::runtime_error("--only-functions " + path.string() + ":" +
                                     std::to_string(number) + ": not a hex address: " + token);
        }
        addresses.insert(static_cast<uint32_t>(value));
    }
    return addresses;
}

const char* shader_stage_name(Stage stage) {
    switch (stage) {
        case Stage::Vertex: return "VS";
        case Stage::Geometry: return "GS";
        case Stage::Pixel: return "PS";
        case Stage::Fetch: return "FS";
    }
    return "??";
}

std::string shader_option(std::span<const std::string_view> arguments,
                          std::string_view name) {
    for (size_t i = 1; i + 1 < arguments.size(); ++i) {
        if (arguments[i] == name) return std::string(arguments[i + 1]);
    }
    return {};
}

int run_shader_extract(std::span<const std::string_view> arguments,
                       std::ostream& output, std::ostream& error) {
    const std::string content = shader_option(arguments, "--content");
    const std::string out_path = shader_option(arguments, "--out");
    if (content.empty() || out_path.empty()) {
        error << "usage: nwiiu-recompile shader-extract --content <dir> "
                 "--out <file.raw>\n";
        return 2;
    }
    std::vector<RawShader> shaders;
    const WalkStats stats = walk_content(
        content, [&](RawShader&& s) { shaders.push_back(std::move(s)); });

    size_t vertex = 0;
    size_t pixel = 0;
    for (const auto& shader : shaders) {
        if (shader.stage == Stage::Vertex) ++vertex;
        if (shader.stage == Stage::Pixel) ++pixel;
    }
    output << "files=" << stats.files << " containers=" << stats.containers
           << " shaders=" << shaders.size() << " VS=" << vertex
           << " PS=" << pixel << " skipped=" << stats.skipped
           << " errors=" << stats.errors << '\n';
    if (!store_corpus(out_path, shaders)) {
        error << "error: cannot write " << out_path << '\n';
        return 1;
    }
    return shaders.empty() ? 1 : 0;
}

int run_shader_inspect(std::span<const std::string_view> arguments,
                       std::ostream& output, std::ostream& error) {
    const std::string in_path = shader_option(arguments, "--in");
    const std::string wanted = shader_option(arguments, "--id");
    if (in_path.empty()) {
        error << "usage: nwiiu-recompile shader-inspect --in <file.raw> "
                 "[--id <hex>]\n";
        return 2;
    }
    std::vector<RawShader> shaders;
    if (!load_corpus(in_path, shaders)) {
        error << "error: cannot read " << in_path << '\n';
        return 1;
    }
    for (const auto& shader : shaders) {
        const std::string hex =
            compute_program_id(shader.stage, shader.regs, shader.program).hex();
        if (!wanted.empty() && hex != wanted) continue;
        output << hex << "  " << shader_stage_name(shader.stage) << "  "
               << shader.program.size()
               << "B  vars=" << shader.reflection.vars.size();
        if (!shader.reflection.samplers.empty()) {
            output << "  samplers=[";
            for (size_t i = 0; i < shader.reflection.samplers.size(); ++i) {
                if (i != 0) output << ',';
                output << shader.reflection.samplers[i].name;
            }
            output << ']';
        }
        output << "  " << shader.origin << '\n';
    }
    return 0;
}

}  // namespace

const analyzer::GameConfig& builtin_profile() {
    static const analyzer::GameConfig profile = [] {
        analyzer::GameConfig config;
        config.project_name = "Wind Waker HD";
        config.target_prefix_override = "wwhd";
        config.target = analyzer::kWwhdEuV0;
        // Mirrors configs/wwhd-eu-v0.toml; nwii::runtime::default_hle_hooks()
        // is the runtime-side copy of the same table.
        config.hle_hooks = {{0x0275F480u, "Yaz0Decode"}};
        return config;
    }();
    return profile;
}

int run_recompile_cli(std::span<const std::string_view> arguments,
                      const analyzer::GameConfig& fallback,
                      std::ostream& output, std::ostream& error) {
    // Shader AOT subcommands run before the recompile argument check, which
    // requires exactly two positional arguments.
    if (!arguments.empty() && arguments.front() == "shader-extract") {
        return run_shader_extract(arguments, output, error);
    }
    if (!arguments.empty() && arguments.front() == "shader-inspect") {
        return run_shader_inspect(arguments, output, error);
    }

    std::vector<std::string_view> positional;
    std::string_view config_path;
    // Unset = take the profile's [generator] default; the flags force on/off.
    std::optional<bool> chain_blocks;
    std::optional<bool> batch_accounting;
    std::optional<bool> lean_guard;
    std::string tar_path;
    bool interpreter_only = false;
    std::string_view only_functions_path;
    for (size_t index = 0; index < arguments.size(); ++index) {
        if (arguments[index] == "--config") {
            if (++index == arguments.size()) {
                positional.clear();
                break;
            }
            config_path = arguments[index];
        } else if (arguments[index] == "--chain-blocks") {
            chain_blocks = true;
        } else if (arguments[index] == "--no-chain-blocks") {
            chain_blocks = false;
        } else if (arguments[index] == "--batch-accounting") {
            batch_accounting = true;
        } else if (arguments[index] == "--no-batch-accounting") {
            batch_accounting = false;
        } else if (arguments[index] == "--lean-guard") {
            lean_guard = true;
        } else if (arguments[index] == "--no-lean-guard") {
            lean_guard = false;
        } else if (arguments[index] == "--tar") {
            if (++index == arguments.size()) {
                positional.clear();
                break;
            }
            tar_path = std::string(arguments[index]);
        } else if (arguments[index] == "--interpreter-only") {
            interpreter_only = true;
        } else if (arguments[index] == "--only-functions") {
            if (++index == arguments.size()) {
                positional.clear();
                break;
            }
            only_functions_path = arguments[index];
        } else {
            positional.push_back(arguments[index]);
        }
    }

    if (positional.size() != 2) {
        error << "usage: nwiiu-recompile [--config <profile.toml>] "
                 "[--[no-]chain-blocks] [--[no-]batch-accounting] "
                 "[--[no-]lean-guard] [--tar <file|->] [--interpreter-only] "
                 "[--only-functions <pcs.txt>] "
                 "<game.rpx> <output-directory>\n"
              << "       nwiiu-recompile shader-extract --content <dir> "
                 "--out <file.raw>\n"
              << "       nwiiu-recompile shader-inspect --in <file.raw> "
                 "[--id <hex>]\n";
        return 2;
    }

    try {
        const analyzer::GameConfig config =
            config_path.empty() ? fallback
                                : analyzer::load_game_config(config_path);
        ProjectOptions project_options;
        project_options.chain_blocks =
            chain_blocks.value_or(config.generator_chain_blocks);
        project_options.batch_accounting =
            batch_accounting.value_or(config.generator_batch_accounting);
        project_options.lean_guard =
            lean_guard.value_or(config.generator_lean_guard);
        project_options.tar_path = tar_path;
        project_options.interpreter_only = interpreter_only;
        if (!only_functions_path.empty()) {
            project_options.only_functions =
                read_address_list(std::filesystem::path(only_functions_path));
        }
        if (project_options.lean_guard && !project_options.chain_blocks) {
            std::fprintf(stderr,
                         "warning: --lean-guard has no effect without "
                         "--chain-blocks\n");
        }
        const auto image = analyzer::load_rpx(positional[0], config.target);
        const auto analysis = analyzer::analyze(image);
        const auto summary =
            generate_native_project(image, analysis, positional[1], config,
                                    project_options);

        std::ostringstream text;
        text.imbue(std::locale::classic());
        text << "Title: "
             << (image.target.name.empty() ? "unidentified" : image.target.name)
             << '\n'
             << "RPX: " << image.sha256 << '\n'
             << "Targets: " << config.target_prefix() << "-native, "
             << config.target_prefix() << "-module\n"
             << "Blocks: " << summary.block_count << '\n'
             << "Instructions: " << summary.instruction_count << '\n'
             << "Shards: " << summary.shard_count << '\n'
             << "Options: chain-blocks="
             << (project_options.chain_blocks ? "on" : "off")
             << " batch-accounting="
             << (project_options.batch_accounting ? "on" : "off")
             << (project_options.lean_guard
                    ? (project_options.chain_blocks ? " lean-guard=on"
                                                    : " lean-guard=on (inactive)")
                    : "")
             << (project_options.interpreter_only
                     ? " interpreter-only=on (no recompiled blocks)"
                     : "");
        if (project_options.only_functions) {
            text << " only-functions=" << summary.functions_kept << '/'
                 << summary.functions_total;
        }
        text << '\n';
        for (const uint32_t hook : summary.uncovered_hooks) {
            text << "WARNING: hook " << std::hex << std::uppercase
                 << std::setw(8) << std::setfill('0') << hook << std::dec
                 << std::nouppercase
                 << " is inside a recompiled block; the runtime will refuse "
                    "it (hooks must sit at a block start)\n";
        }
        // --tar -: stdout carries the archive, the summary goes to stderr.
        (tar_path == "-" ? error : output) << text.str();
        return 0;
    } catch (const std::exception& exception) {
        error << "nwiiu-recompile: " << exception.what() << '\n';
        return 2;
    }
}
} // namespace nwiiu::recomp
