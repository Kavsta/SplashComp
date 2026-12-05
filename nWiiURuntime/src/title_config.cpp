#include "runtime/title_config.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>

namespace nwii::runtime::titlecfg {
namespace {

std::string trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return std::string(s.substr(a, b - a));
}

std::mutex g_root_mutex;
std::filesystem::path g_root;

}  // namespace

std::filesystem::path repo_base(const std::filesystem::path& toml_file) {
    const auto dir = toml_file.parent_path();
    if (dir.filename() == "configs") {
        return dir.parent_path();
    }
    return dir;
}

ParseResult parse_shader_list(std::string_view text, const std::filesystem::path& base) {
    ParseResult r;
    ShaderList sl;
    bool in = false, found = false;
    std::istringstream input{std::string(text)};
    std::string line;
    while (std::getline(input, line)) {
        // strip a comment that is not inside the quoted value
        const auto lastq = line.rfind('"');
        const auto hash = line.find('#', lastq == std::string::npos ? 0 : lastq);
        if (hash != std::string::npos) line.erase(hash);
        const std::string t = trim(line);
        if (t.empty()) continue;
        if (t.front() == '[') {
            in = t == "[shader_list]";
            found |= in;
            continue;
        }
        if (!in) continue;
        const auto eq = t.find('=');
        if (eq == std::string::npos) {
            r.error = "malformed line in [shader_list]: " + t;
            return r;
        }
        const std::string key = trim(t.substr(0, eq));
        const std::string val = trim(t.substr(eq + 1));
        if (val.size() < 2 || val.front() != '"' || val.back() != '"') {
            r.error = "[shader_list] " + key + " must be a quoted string";
            return r;
        }
        const std::string v = val.substr(1, val.size() - 2);
        const auto path = [&](const std::string& p) -> std::filesystem::path {
            if (p.empty()) return {};
            const std::filesystem::path fp(p);
            return fp.is_absolute() ? fp : base / fp;
        };
        if (key == "list") sl.list = path(v);
        else if (key == "signatures") sl.signatures = path(v);
        else if (key == "allow") sl.allow = path(v);
        else if (key == "gates") sl.gates = v;
        else {
            r.error = "unknown [shader_list] key '" + key + "'";
            return r;
        }
    }
    if (found) {
        if (sl.list.empty()) {
            r.error = "[shader_list] has no list";
            return r;
        }
        r.shader_list = std::move(sl);
    }
    return r;
}

ParseResult load_shader_list(const std::filesystem::path& toml_file) {
    std::ifstream in(toml_file, std::ios::binary);
    if (!in) {
        ParseResult r;
        r.error = "cannot read " + toml_file.string();
        return r;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return parse_shader_list(ss.str(), repo_base(toml_file));
}

Decision decide(const char* shader_list_env, const char* prewarm_list_env,
                const std::optional<ShaderList>& cfg, bool list_exists) {
    Decision d;
    const bool on = shader_list_env != nullptr && shader_list_env[0] == '1';
    if (!on) {
        d.why = "off";
        return d;
    }
    if (prewarm_list_env != nullptr && prewarm_list_env[0] == '0' && prewarm_list_env[1] == '\0') {
        d.why = "opted-out";  // NWIIU_PREWARM_LIST=0
        return d;
    }
    if (prewarm_list_env != nullptr && prewarm_list_env[0] != '\0') {
        d.why = "env-list";  // an explicit list wins
        return d;
    }
    if (!cfg) {
        d.why = "no-section";
        return d;
    }
    if (!list_exists) {
        d.why = "list-missing";
        return d;
    }
    d.set_list = true;
    d.list = cfg->list.string();
    d.sigs = cfg->signatures.string();
    d.why = "profile";
    return d;
}

bool shader_list_enabled() {
    const char* v = std::getenv("NWIIU_SHADER_LIST");
    return v != nullptr && v[0] == '1';
}

bool apply_env() {
    if (!shader_list_enabled()) {
        return false;
    }
    const char* toml = std::getenv("NWIIU_TITLE_CONFIG");
    std::optional<ShaderList> cfg;
    std::string err;
    if (toml != nullptr && toml[0] != '\0') {
        auto r = load_shader_list(toml);
        cfg = std::move(r.shader_list);
        err = std::move(r.error);
    } else {
        err = "NWIIU_TITLE_CONFIG unset";
    }
    std::error_code ec;
    const bool exists = cfg && std::filesystem::exists(cfg->list, ec);
    const auto d = decide(std::getenv("NWIIU_SHADER_LIST"), std::getenv("NWIIU_PREWARM_LIST"),
                          cfg, exists);
    if (d.set_list) {
        setenv("NWIIU_PREWARM_LIST", d.list.c_str(), 0);
        if (!d.sigs.empty()) setenv("NWIIU_PREWARM_SIGS", d.sigs.c_str(), 0);
    }
    std::fprintf(stderr, "SHADER-LIST-CONFIG %s list=%s%s%s\n", d.why.c_str(),
                 d.set_list ? d.list.c_str() : "-", err.empty() ? "" : " error=",
                 err.c_str());
    return d.set_list;
}

void set_title_root(const std::filesystem::path& root) {
    std::lock_guard lock(g_root_mutex);
    g_root = root;
}

std::filesystem::path title_root() {
    std::lock_guard lock(g_root_mutex);
    return g_root;
}

}  // namespace nwii::runtime::titlecfg
