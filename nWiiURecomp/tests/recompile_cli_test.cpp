#include "nwiiu/recomp/recompile_cli.h"

#include "nwiiu/analyzer/hash.h"
#include "nwiiu/analyzer/target.h"
#include "test_support.h"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
constexpr std::string_view kUsage =
    "usage: nwiiu-recompile [--config <profile.toml>] "
    "[--[no-]chain-blocks] [--[no-]batch-accounting] "
    "[--[no-]lean-guard] [--tar <file|->] [--interpreter-only] "
    "[--only-functions <pcs.txt>] "
    "<game.rpx> <output-directory>\n"
    "       nwiiu-recompile shader-extract --content <dir> --out <file.raw>\n"
    "       nwiiu-recompile shader-inspect --in <file.raw> [--id <hex>]\n";

std::string read_text(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>()};
}

std::string quote(const std::filesystem::path& path) {
    return '"' + path.string() + '"';
}

int configure(const std::filesystem::path& build,
              std::string_view generated_program, std::string_view suffix,
              std::filesystem::path& log) {
    log = build.parent_path() / ("configure-" + std::string(suffix) + ".log");
    std::string command = quote(NWIIU_CMAKE_COMMAND) + " -S " +
                          quote(NWIIU_SOURCE_DIR) + " -B " + quote(build);
    if (!generated_program.empty()) {
        command += " -DNWIIU_GENERATED_PROGRAM=" +
                   quote(std::filesystem::path(generated_program));
    }
    command += " >" + quote(log) + " 2>&1";
    return std::system(command.c_str());
}

// Every regular file under `root`, by relative path, with its bytes.
std::map<std::string, std::string> tree_bytes(
    const std::filesystem::path& root) {
    std::map<std::string, std::string> files;
    for (const auto& entry :
         std::filesystem::recursive_directory_iterator(root)) {
        if (entry.is_regular_file()) {
            files[std::filesystem::relative(entry.path(), root).string()] =
                read_text(entry.path());
        }
    }
    return files;
}

void require_unchanged(const std::filesystem::path& output) {
    test::require(std::filesystem::is_directory(output),
                  "invalid input preserves output directory");
    test::require(read_text(output / "sentinel.txt") == "keep",
                  "invalid input preserves output contents");
    test::require(std::distance(std::filesystem::directory_iterator(output),
                               std::filesystem::directory_iterator{}) == 1,
                  "invalid input creates no output files");
}
} // namespace

int main() {
    test::TempDir temp;
    const auto fixture = temp.path() / "fixture.rpx";
    const auto bytes = test::build_test_rpx();
    test::write_bytes(fixture, bytes);
    const std::string fixture_argument = fixture.string();

    const auto protected_output = temp.path() / "protected";
    std::filesystem::create_directory(protected_output);
    std::ofstream(protected_output / "sentinel.txt") << "keep";
    const std::string protected_output_argument = protected_output.string();

    {
        std::ostringstream out;
        std::ostringstream error;
        const std::array<std::string_view, 0> arguments{};
        test::require(nwiiu::recomp::run_recompile_cli(
                          arguments, nwiiu::recomp::builtin_profile(), out, error) ==
                          2,
                      "no arguments returns usage error");
        test::require(out.str().empty(), "no arguments has no stdout");
        test::require(error.str() == kUsage, "no arguments exact usage");
        require_unchanged(protected_output);
    }

    {
        std::ostringstream out;
        std::ostringstream error;
        const std::array<std::string_view, 3> arguments{
            fixture_argument, protected_output_argument, "extra"};
        test::require(nwiiu::recomp::run_recompile_cli(
                          arguments, nwiiu::recomp::builtin_profile(), out, error) ==
                          2,
                      "extra arguments returns usage error");
        test::require(out.str().empty(), "extra arguments has no stdout");
        test::require(error.str() == kUsage, "extra arguments exact usage");
        require_unchanged(protected_output);
    }

    {
        const auto bad = temp.path() / "bad.rpx";
        const std::array<std::byte, 4> bad_bytes{};
        test::write_bytes(bad, bad_bytes);
        const std::string bad_argument = bad.string();
        std::ostringstream out;
        std::ostringstream error;
        const std::array<std::string_view, 2> arguments{
            bad_argument, protected_output_argument};
        test::require(nwiiu::recomp::run_recompile_cli(
                          arguments, nwiiu::recomp::builtin_profile(), out, error) ==
                          2,
                      "malformed RPX returns input error");
        test::require(out.str().empty(), "malformed RPX has no stdout");
        test::require(error.str() ==
                          "nwiiu-recompile: RPX validation error\n",
                      "malformed RPX exact diagnostic: " + error.str());
        require_unchanged(protected_output);
    }

    {
        std::ostringstream out;
        std::ostringstream error;
        const std::array<std::string_view, 2> arguments{
            fixture_argument, protected_output_argument};
        test::require(nwiiu::recomp::run_recompile_cli(
                          arguments, nwiiu::recomp::builtin_profile(), out, error) ==
                          2,
                      "production target rejects hash-mismatched RPX");
        test::require(out.str().empty(), "hash mismatch has no stdout");
        test::require(error.str() ==
                          "nwiiu-recompile: RPX validation error\n",
                      "hash mismatch exact diagnostic");
        require_unchanged(protected_output);
    }

    const std::string hash = nwiiu::analyzer::sha256_file(fixture);
    // A profile for the synthesized fixture: the same shape a real game gets,
    // pinned to this build so the loader still authenticates something.
    nwiiu::analyzer::GameConfig fixture_profile;
    fixture_profile.project_name = "Fixture";
    fixture_profile.target_prefix_override = "wwhd";
    fixture_profile.target = {"fixture", "fixture", 0, hash, 0x02000000,
                              "fixture title"};
    const auto generated = temp.path() / "generated";
    const std::string generated_argument = generated.string();
    {
        std::ostringstream out;
        std::ostringstream error;
        const std::array<std::string_view, 2> arguments{
            fixture_argument, generated_argument};
        test::require(nwiiu::recomp::run_recompile_cli(
                          arguments, fixture_profile, out, error) == 0,
                      "valid fixture recompiles");
        test::require(error.str().empty(), "valid fixture has no stderr");
        test::require(out.str() ==
                          "Title: fixture title\nRPX: " + hash +
                              "\nTargets: wwhd-native, wwhd-module"
                              "\nBlocks: 6\nInstructions: 6\nShards: 1\n"
                              "Options: chain-blocks=off batch-accounting=off\n",
                      "valid fixture deterministic summary: " + out.str());
        test::require(std::filesystem::is_regular_file(generated /
                                                       "program.cmake"),
                      "valid fixture emits project");
    }

    // tphd-perf --tar <file>: same summary on stdout, no output directory,
    // the archive holds the directory output's files under "<name>/".
    {
        const auto archive = temp.path() / "generated.tar";
        const auto never = temp.path() / "tar-only";
        const std::string archive_argument = archive.string();
        const std::string never_argument = never.string();
        std::ostringstream out;
        std::ostringstream error;
        const std::array<std::string_view, 4> arguments{
            "--tar", archive_argument, fixture_argument, never_argument};
        test::require(nwiiu::recomp::run_recompile_cli(
                          arguments, fixture_profile, out, error) == 0,
                      "--tar recompiles");
        test::require(out.str().find("Shards: 1\n") != std::string::npos,
                      "--tar <file> keeps the summary on stdout");
        test::require(!std::filesystem::exists(never), "--tar makes no output directory");
        const std::string tar = read_text(archive);
        for (const auto& [name, bytes] : tree_bytes(generated)) {
            const std::string member = "tar-only/" + name;
            const size_t at = tar.find(member);
            test::require(at != std::string::npos && at % 512 == 0,
                          "--tar member header for " + name);
            test::require(tar.compare(at + 512, bytes.size(), bytes) == 0,
                          "--tar member bytes for " + name);
        }
        std::ostringstream missing_out;
        std::ostringstream missing_error;
        const std::array<std::string_view, 1> missing{"--tar"};
        test::require(nwiiu::recomp::run_recompile_cli(missing, fixture_profile,
                                                       missing_out, missing_error) == 2 &&
                          missing_error.str() == kUsage,
                      "--tar without a value is a usage error");
    }

    // The profile's [generator] table sets the defaults of --chain-blocks /
    // --batch-accounting: the same bytes as the flags, and --no-* restores
    // the plain output.
    {
        const auto run = [&](const nwiiu::analyzer::GameConfig& profile,
                             std::vector<std::string_view> flags,
                             const std::filesystem::path& output) {
            const std::string output_argument = output.string();
            flags.push_back(fixture_argument);
            flags.push_back(output_argument);
            std::ostringstream out;
            std::ostringstream error;
            const int code =
                nwiiu::recomp::run_recompile_cli(flags, profile, out, error);
            return std::pair{code, out.str()};
        };
        nwiiu::analyzer::GameConfig chained_profile = fixture_profile;
        chained_profile.generator_chain_blocks = true;
        chained_profile.generator_batch_accounting = true;

        const auto by_flags = temp.path() / "by-flags";
        const auto [flags_code, flags_out] =
            run(fixture_profile, {"--chain-blocks", "--batch-accounting"},
                by_flags);
        test::require(flags_code == 0, "flags recompile");
        test::require(flags_out.find("Options: chain-blocks=on "
                                     "batch-accounting=on\n") !=
                          std::string::npos,
                      "flags reported: " + flags_out);

        const auto by_profile = temp.path() / "by-profile";
        const auto [profile_code, profile_out] =
            run(chained_profile, {}, by_profile);
        test::require(profile_code == 0, "profile defaults recompile");
        test::require(profile_out == flags_out,
                      "profile defaults report the same options");
        test::require(tree_bytes(by_profile) == tree_bytes(by_flags),
                      "profile defaults generate the flags' bytes");
        test::require(tree_bytes(by_profile) != tree_bytes(generated),
                      "chained output differs from the plain output");

        const auto forced_off = temp.path() / "forced-off";
        const auto [off_code, off_out] =
            run(chained_profile, {"--no-chain-blocks", "--no-batch-accounting"},
                forced_off);
        test::require(off_code == 0, "--no-* recompile");
        test::require(off_out.find("Options: chain-blocks=off "
                                   "batch-accounting=off\n") !=
                          std::string::npos,
                      "--no-* reported: " + off_out);
        test::require(tree_bytes(forced_off) == tree_bytes(generated),
                      "--no-* overrides the profile back to the plain output");

        // pm19 --lean-guard: reported only when on; the profile key and
        // --no-lean-guard follow the same override rules.
        const auto [lean_code, lean_out] =
            run(fixture_profile,
                {"--chain-blocks", "--batch-accounting", "--lean-guard"},
                temp.path() / "lean");
        test::require(lean_code == 0 &&
                          lean_out.find("Options: chain-blocks=on "
                                        "batch-accounting=on lean-guard=on\n") !=
                              std::string::npos,
                      "--lean-guard reported: " + lean_out);
        nwiiu::analyzer::GameConfig lean_profile = chained_profile;
        lean_profile.generator_lean_guard = true;
        const auto [lp_code, lp_out] =
            run(lean_profile, {}, temp.path() / "lean-profile");
        test::require(lp_code == 0 &&
                          lp_out.find("lean-guard=on\n") != std::string::npos,
                      "profile lean_guard reported: " + lp_out);
        const auto [ln_code, ln_out] =
            run(lean_profile, {"--no-lean-guard"}, temp.path() / "lean-no");
        test::require(ln_code == 0 &&
                          ln_out.find("lean-guard") == std::string::npos,
                      "--no-lean-guard overrides the profile: " + ln_out);
        test::require(tree_bytes(temp.path() / "lean-no") ==
                          tree_bytes(by_flags),
                      "--no-lean-guard generates the unflagged bytes");

        // wwhd2 --interpreter-only: reported, no shard emitted, the rest of
        // the project (runner, registry, module, program.cmake) is.
        const auto interp = temp.path() / "interp";
        const auto [io_code, io_out] =
            run(fixture_profile, {"--interpreter-only"}, interp);
        test::require(io_code == 0 &&
                          io_out.find("\nBlocks: 0\nInstructions: 0\nShards: 0\n") !=
                              std::string::npos &&
                          io_out.find(" interpreter-only=on (no recompiled blocks)\n") !=
                              std::string::npos,
                      "--interpreter-only reported: " + io_out);
        test::require(!std::filesystem::exists(interp / "block_0000.cpp") &&
                          std::filesystem::is_regular_file(interp / "main.cpp") &&
                          std::filesystem::is_regular_file(interp / "program.cmake"),
                      "--interpreter-only emits the project without shards");

        // wwhd2 --only-functions: an exec-profile style list keeps a subset.
        const auto list = temp.path() / "pcs.txt";
        std::ofstream(list) << "# exec profile\n02000000 17\n\n";
        const std::string list_argument = list.string();
        const auto [of_code, of_out] =
            run(fixture_profile, {"--only-functions", list_argument}, temp.path() / "only");
        test::require(of_code == 0 && of_out.find(" only-functions=") != std::string::npos &&
                          of_out.find("\nBlocks: 6\n") == std::string::npos,
                      "--only-functions reported and keeps fewer blocks: " + of_out);
        const auto bad = temp.path() / "bad.txt";
        std::ofstream(bad) << "nothex\n";
        const std::string bad_argument = bad.string();
        const auto [bad_code, bad_out] =
            run(fixture_profile, {"--only-functions", bad_argument}, temp.path() / "bad-out");
        test::require(bad_code == 2, "--only-functions with a bad line fails");
    }

    std::filesystem::path log;
    test::require(configure(temp.path() / "build-unset", {}, "unset", log) == 0,
                  "root configures without generated program");

    test::require(configure(temp.path() / "build-relative",
                            "relative-generated", "relative", log) != 0,
                  "root rejects relative generated program");
    test::require(read_text(log).find(
                      "NWIIU_GENERATED_PROGRAM must be an absolute path") !=
                      std::string::npos,
                  "relative generated program diagnostic");

    const auto missing = temp.path() / "missing";
    test::require(configure(temp.path() / "build-missing", missing.string(),
                            "missing", log) != 0,
                  "root rejects missing generated program");
    test::require(read_text(log).find(
                      "NWIIU_GENERATED_PROGRAM does not contain program.cmake") !=
                      std::string::npos,
                  "missing generated program diagnostic");

    test::require(configure(temp.path() / "build-generated", generated.string(),
                            "generated", log) == 0,
                  "root includes generated program");
}
