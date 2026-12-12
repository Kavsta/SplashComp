#pragma once

#include "runtime/execution_image.h"
#include "runtime/executor.h"
#include "runtime/wua_vfs.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nwii::runtime {
class CafeRuntime;

class CafeFilesystem {
public:
    CafeFilesystem(ExecutionImage& image, std::filesystem::path title_root,
                   std::optional<std::filesystem::path> save_root);
    CafeFilesystem(const CafeFilesystem&) = delete;
    CafeFilesystem& operator=(const CafeFilesystem&) = delete;
    CafeFilesystem(CafeFilesystem&&) = delete;
    CafeFilesystem& operator=(CafeFilesystem&&) = delete;

    void register_handlers(CafeRuntime& runtime);

    // tphd-render NWIIU_FS_EARLY_INIT=1 (default off; on in NWIIU_PROFILE=tphd):
    // the filesystem counts as initialised before FSInit, like Cemu
    // (coreinit_FS.cpp sFSInitialized = true: "some games rely on FSInit being
    // called before main()? Twilight Princess for example reads files before it
    // calls FSInit"). Off, FSAddClient / FSInitCmdBlock / commands before FSInit
    // fail (FATAL / FS_ERROR_NOT_INIT), so Twilight Princess HD never loaded
    // InputMap_game.binput (its controller mapping) and los.bin.
    static bool early_init_enabled(const char* value) {
        return value != nullptr && value[0] != '\0' && value[0] != '0';
    }
    bool initialized() const { return fs_initialized_; }

    // tphd-hle: FS*Async completion. The async entry points run the matching
    // synchronous command at once (the content is local) and then post the
    // FSAsyncResult message to the caller's ioMsgQueue through this hook
    // (Machine wires it to the coreinit message queue; false = queue full).
    using AsyncPost = std::function<bool(uint32_t queue, uint32_t message,
                                         uint32_t pc)>;
    void set_async_post(AsyncPost post) { async_post_ = std::move(post); }
    // Guest layout of the FSAsyncResult kept inside the caller's FSCmdBlock.
    static constexpr uint32_t kAsyncResultOffset = 0x900;
    static constexpr uint32_t kAsyncResultSize = 0x30;
    static constexpr uint32_t kAsyncMessageType = 8;

    std::optional<std::filesystem::path>
    resolve_content_path(std::string_view guest_path) const noexcept;

    // True when the title root is a .wua archive served in place.
    bool wua_backed() const { return static_cast<bool>(wua_); }

    // The save root the launch was given (--save-root), canonical; nullopt without one.
    const std::optional<std::filesystem::path>& save_root() const { return save_root_; }

private:
    struct OpenMode {
        bool read{};
        bool write{};
        bool truncate{};
        bool append{};
        bool create{};
    };

    struct File {
        uint32_t client{};
        std::filesystem::path path;
        std::fstream stream;
        // .wua file: reads go through this buffer (set as the stream's rdbuf
        // after the File is stored; a moved fstream keeps its own buffer).
        std::unique_ptr<std::streambuf> wua_buf;
        std::vector<uint8_t> decoded_contents;
        uint64_t position{};
        bool read{};
        bool write{};
        bool append{};
        bool namespace_writable{};
        bool system_language{};
    };

    struct DirectoryEntry {
        std::string name;
        uint32_t flags{};
        uint32_t mode{};
        uint32_t size{};
    };

    struct Directory {
        uint32_t client{};
        std::vector<DirectoryEntry> entries;
        size_t position{};
    };

    struct ResolvedPath {
        std::filesystem::path path;
        bool writable{};
    };

    static bool contains(const std::filesystem::path& root,
                         const std::filesystem::path& candidate);
    static bool invalid_relative(std::string_view path);
    static std::optional<OpenMode> parse_mode(std::string_view mode);
    static int32_t error_from_code(const std::error_code& error);
    static std::filesystem::path canonical_root(
        const std::filesystem::path& path) noexcept;

    std::optional<std::filesystem::path> resolve_under(
        const std::filesystem::path& root, std::string_view relative,
        bool allow_missing, int32_t& detail) const noexcept;
    std::optional<ResolvedPath> resolve_content(
        std::string_view guest_path, bool allow_missing,
        int32_t& detail, uint32_t client = 0) const noexcept;
    std::optional<ResolvedPath> resolve_save(uint8_t slot,
                                             std::string_view guest_path,
                                             bool allow_missing,
                                             int32_t& detail) const noexcept;
    std::optional<std::filesystem::path> save_slot(uint8_t slot,
                                                   int32_t& detail) const;

    std::optional<std::string> guest_string(uint32_t address,
                                            uint32_t limit,
                                            uint32_t pc) const;
    void write_stat(uint32_t address, const std::filesystem::path& path,
                    bool writable, uint32_t pc);
    void write_stat(uint32_t address, const DirectoryEntry& entry,
                    uint32_t pc);
    void write_directory_entry(uint32_t address,
                               const DirectoryEntry& entry, uint32_t pc);
    // .wua helpers: the content root of an archive is a virtual path
    // "<file>.wua/<layer>/content"; nothing exists on disk there.
    std::optional<std::string> wua_relative(
        const std::filesystem::path& path) const;
    std::optional<ResolvedPath> resolve_wua(std::string_view relative,
                                            int32_t& detail) const;
    std::optional<std::vector<DirectoryEntry>> snapshot_directory(
        const std::filesystem::path& path, bool writable,
        int32_t& detail) const;

    int32_t finish(uint32_t client, int32_t detail, uint32_t error_mask);
    int32_t success(uint32_t client, int32_t result = 0);
    std::optional<int32_t> command_failure(uint32_t client, uint32_t command,
                                           uint32_t error_mask);
    int32_t open_file(uint32_t client, uint32_t command,
                      std::string_view guest_path, std::string_view mode,
                      uint32_t output_handle, uint32_t error_mask,
                      bool save, uint8_t slot, uint32_t pc);
    int32_t open_directory(uint32_t client, uint32_t command,
                           std::string_view guest_path,
                           uint32_t output_handle, uint32_t error_mask,
                           bool save, uint8_t slot, uint32_t pc);
    void close_client_handles(uint32_t client);
    uint32_t allocate_handle();
    int32_t complete_async(CPUContext& cpu, uint32_t client, uint32_t block,
                           uint32_t async_data, int32_t result);

    ExecutionImage& image_;
    GuestMemory& memory_;
    std::filesystem::path content_root_;
    std::shared_ptr<wua::Archive> wua_;
    std::optional<std::filesystem::path> save_root_;
    bool fs_initialized_{};
    bool save_initialized_{};
    uint32_t next_handle_{1};
    std::set<uint32_t> clients_;
    std::map<uint32_t, std::string> current_directories_;
    std::set<uint32_t> commands_;
    std::map<uint32_t, uint32_t> command_priorities_;
    std::map<uint32_t, int32_t> last_errors_;
    std::map<uint32_t, std::array<uint32_t, 3>> notifications_;
    std::map<uint32_t, File> files_;
    std::map<uint32_t, Directory> directories_;
    std::map<std::string, std::function<int32_t(CPUContext&)>> sync_ops_;
    AsyncPost async_post_;
};
} // namespace nwii::runtime
