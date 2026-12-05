#pragma once

// csshaderlist S1: the title profile's `[shader_list]` section
// (configs/<title>.toml), read by the runtime at start.
//
//   [shader_list]
//   list       = "configs/<title>/<title>.nwpl"   pipeline list (keys + state only)
//   signatures = "configs/<title>/<title>.nwsg"   vertex fetch layouts (no programs)
//   gates      = "raster,formats"                 gates the list was harvested under
//   allow      = "configs/<title>/live-allow.tsv" release-gate allowlist (tools only)
//
// Relative paths are relative to the repo root: the parent of the directory
// holding the toml when that directory is named `configs`, else the toml's
// own directory.
//
//   NWIIU_TITLE_CONFIG=<toml>  profile file (the launcher sets it)
//   NWIIU_SHADER_LIST=1        use the profile's list (default off): when
//                              NWIIU_PREWARM_LIST is unset it becomes the
//                              profile list; NWIIU_PREWARM_LIST=<file> wins;
//                              NWIIU_PREWARM_LIST=0 opts out. Also enables
//                              the first-launch scan (S2) and exports
//                              NWIIU_PREWARM_SIGS=<signatures>.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace nwii::runtime::titlecfg {

struct ShaderList {
    std::filesystem::path list, signatures, allow;
    std::string gates;
};

struct ParseResult {
    std::optional<ShaderList> shader_list;  // nullopt: no [shader_list] section
    std::string error;                      // malformed section
};

std::filesystem::path repo_base(const std::filesystem::path& toml_file);
ParseResult parse_shader_list(std::string_view toml_text,
                              const std::filesystem::path& base);
ParseResult load_shader_list(const std::filesystem::path& toml_file);

// Env precedence (pure; tested). `shader_list_env` = NWIIU_SHADER_LIST,
// `prewarm_list_env` = NWIIU_PREWARM_LIST.
struct Decision {
    bool set_list = false;     // export NWIIU_PREWARM_LIST = list
    std::string list, sigs;    // values to export
    std::string why;           // one word for the log line
};
Decision decide(const char* shader_list_env, const char* prewarm_list_env,
                const std::optional<ShaderList>& cfg, bool list_exists);

// Reads NWIIU_TITLE_CONFIG, decides and exports (setenv overwrite=0 for
// NWIIU_PREWARM_LIST / NWIIU_PREWARM_SIGS). Logs one SHADER-LIST-CONFIG line
// when NWIIU_SHADER_LIST=1. Returns true when a list was exported.
bool apply_env();

bool shader_list_enabled();  // NWIIU_SHADER_LIST=1

// The title root the runner was started with (the dump: code/, content/),
// recorded by the filesystem layer so the renderer can scan its shaders.
void set_title_root(const std::filesystem::path& root);
std::filesystem::path title_root();

}  // namespace nwii::runtime::titlecfg
