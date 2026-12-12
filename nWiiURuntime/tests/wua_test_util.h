#pragma once
// Test helper: build a tiny .wua (ZArchive) from in-memory files or a folder.
#include "zarchive/zarchivewriter.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace wua_test {
struct Sink {
    std::ofstream out;
};
inline void on_new_file(const int32_t, void*) {}
inline void on_data(const void* data, size_t length, void* ctx) {
    static_cast<Sink*>(ctx)->out.write(static_cast<const char*>(data),
                                       static_cast<std::streamsize>(length));
}

// files: archive path ("0005000010143600_v0/content/a.bin") -> bytes.
// Directories are created from the paths; `empty_dirs` are extra dirs.
inline void build(const std::filesystem::path& out_path,
                  const std::map<std::string, std::string>& files,
                  const std::vector<std::string>& empty_dirs = {}) {
    Sink sink;
    sink.out.open(out_path, std::ios::binary);
    ZArchiveWriter writer(on_new_file, on_data, &sink);
    for (const auto& dir : empty_dirs) {
        writer.MakeDir(dir.c_str(), true);
    }
    for (const auto& [path, bytes] : files) {
        const auto slash = path.find_last_of('/');
        if (slash != std::string::npos) {
            writer.MakeDir(path.substr(0, slash).c_str(), true);
        }
        writer.StartNewFile(path.c_str());
        writer.AppendData(bytes.data(), bytes.size());
    }
    writer.Finalize();
    sink.out.flush();
}

inline void pack_folder(const std::filesystem::path& folder, const std::string& sub,
                        const std::filesystem::path& out_path) {
    std::map<std::string, std::string> files;
    std::vector<std::string> dirs;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(folder)) {
        const auto rel = sub + "/" + entry.path().lexically_relative(folder).generic_string();
        if (entry.is_directory()) {
            dirs.push_back(rel);
        } else if (entry.is_regular_file()) {
            std::ifstream in(entry.path(), std::ios::binary);
            files[rel] = std::string(std::istreambuf_iterator<char>(in), {});
        }
    }
    build(out_path, files, dirs);
}

// Deterministic non-compressible-ish bytes so multi-block reads are checked.
inline std::string pattern(size_t size, uint32_t seed) {
    std::string out(size, '\0');
    uint32_t x = seed * 2654435761u + 12345u;
    for (auto& c : out) {
        x = x * 1664525u + 1013904223u;
        c = static_cast<char>(x >> 24);
    }
    return out;
}
} // namespace wua_test
