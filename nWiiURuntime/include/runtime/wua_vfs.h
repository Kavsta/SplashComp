#pragma once

// Read-only view of a Wii U .wua (ZArchive) holding decrypted Loadiine-layout
// titles in subfolders named <16-hex titleID>_v<decimal version>. Generic, no
// game content: the runtime (CafeFilesystem) and tools use it so a game path
// that is a .wua is served in place, like a folder.
//
// Overlay: the selected base title is overlaid by its update (same low 32 bits
// of the title id, high word 0005000E, highest version), update files win and
// directory listings merge. DLC (0005000C) is listed but not overlaid: it
// lives under /vol/aoc, not /vol/content.

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <streambuf>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class ZArchiveReader;

namespace nwii::runtime::wua {

// True when the build has the zstd-backed reader (NWIIU_HAVE_ZSTD).
bool supported();
// True for an existing regular file whose name ends in .wua (case-insensitive).
bool is_wua_file(const std::filesystem::path& path);

struct TitleDir {
    std::string dir;          // "0005000010143600_v0"
    uint64_t title_id{};
    uint32_t version{};
};
// Parses "<16 hex>_v<decimal>"; nullopt for anything else.
std::optional<TitleDir> parse_title_dir(std::string_view name);

struct Entry {
    std::string name;
    bool is_dir{};
    uint64_t size{};
};
struct Node {
    uint32_t handle{};
    bool is_dir{};
    uint64_t size{};
};

class Archive : public std::enable_shared_from_this<Archive> {
public:
    // title_override: exact subfolder name, or empty for the automatic pick
    // (env NWIIU_WUA_TITLE is honoured by the caller). On failure returns
    // nullptr and fills *error.
    static std::shared_ptr<Archive> open(const std::filesystem::path& path,
                                         const std::string& title_override,
                                         std::string* error,
                                         bool overlay_update = true);
    ~Archive();

    const std::vector<TitleDir>& titles() const { return titles_; }
    // Subfolder names that overlay each other, highest priority first
    // (update before base).
    const std::vector<std::string>& layers() const { return layers_; }
    const std::filesystem::path& path() const { return path_; }

    // `relative` is under a Loadiine root ("content/Cafe/x.bin", "code/x.rpx"),
    // case-insensitive, '/' or '\\'. `canonical` receives the true-case path.
    std::optional<Node> find(std::string_view relative,
                             std::string* canonical = nullptr);
    std::optional<std::vector<Entry>> list(std::string_view relative);
    uint64_t read(const Node& node, uint64_t offset, uint64_t length,
                  void* out);
    // Seekable istream-style buffer over one file (64 KiB window).
    std::unique_ptr<std::streambuf> open_file(std::string_view relative);

    // Whole file at once (rpx extraction, tests).
    std::optional<std::vector<uint8_t>> read_all(std::string_view relative);

    // Number of failed block reads since open (corrupt/truncated archive).
    uint64_t read_errors() const { return read_errors_.load(std::memory_order_relaxed); }

    // SHA-256 over the archive with the footer hash zeroed vs the stored one.
    static bool verify_integrity(const std::filesystem::path& path,
                                 std::string* error);

private:
    Archive() = default;
    struct Resolved {
        size_t layer{};
        std::string canonical;   // true-case path inside the layer
        Node node;
    };
    std::optional<Resolved> resolve_locked(std::string_view relative);
    std::optional<Resolved> resolve_in_layer(size_t layer,
                                             std::string_view relative,
                                             bool& blocked);

    std::filesystem::path path_;
#ifdef NWIIU_HAVE_ZSTD
    std::unique_ptr<ZArchiveReader> reader_;
#endif
    std::vector<TitleDir> titles_;
    std::vector<std::string> layers_;
    std::mutex mutex_;
    std::unordered_map<std::string, std::optional<Resolved>> cache_;
    std::atomic<uint64_t> read_errors_{};
    friend class FileBuf;
};

// For a runner given a .wua instead of <dump>/code/<name>.rpx: extracts the
// title's main executable (the only code/*.rpx, else NWIIU_WUA_RPX, else the
// first by name) to <cache>/<digest>/code/ and returns its path. The cache is
// $NWIIU_WUA_CACHE or the current user's cache directory. Returns nullopt on failure.
std::optional<std::filesystem::path> extract_main_rpx(
    const std::filesystem::path& wua_file, std::string* error);

// Also materialize overlaid code/*.rpl and meta/meta.xml, when present, for
// runners that load title modules and metadata from the executable's folder.
std::optional<std::filesystem::path> extract_title_code(
    const std::filesystem::path& wua_file, std::string* error);

// Picks the base title (and its update) out of `titles`. Rules: override name
// wins; else the base game 00050000xxxxxxxx with the lowest title id order
// (a .wua of one game has one); with no 00050000 title, the first title.
std::vector<std::string> pick_layers(const std::vector<TitleDir>& titles,
                                     const std::string& title_override,
                                     bool overlay_update = true);

} // namespace nwii::runtime::wua
