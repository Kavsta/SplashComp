#include "runtime/wua_vfs.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <ios>

#ifdef NWIIU_HAVE_ZSTD
#include "zarchive/zarchivereader.h"
extern "C" {
#include "sha_256.h"
}
#endif

namespace nwii::runtime::wua {
namespace {
std::string lower(std::string_view text) {
    std::string out(text);
    for (auto& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

// Splits on '/' and '\\', drops empty and "." components; false on "..".
bool split_path(std::string_view path, std::vector<std::string>& out) {
    size_t start = 0;
    while (start <= path.size()) {
        size_t end = start;
        while (end < path.size() && path[end] != '/' && path[end] != '\\') {
            ++end;
        }
        const auto part = path.substr(start, end - start);
        if (part == "..") {
            return false;
        }
        if (!part.empty() && part != ".") {
            out.emplace_back(part);
        }
        start = end + 1;
    }
    return true;
}

std::string join(const std::vector<std::string>& parts) {
    std::string out;
    for (const auto& part : parts) {
        if (!out.empty()) {
            out += '/';
        }
        out += part;
    }
    return out;
}

bool hex16(std::string_view text, uint64_t& value) {
    if (text.size() != 16) {
        return false;
    }
    value = 0;
    for (const char c : text) {
        value <<= 4;
        if (c >= '0' && c <= '9') {
            value |= static_cast<uint64_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            value |= static_cast<uint64_t>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            value |= static_cast<uint64_t>(c - 'A' + 10);
        } else {
            return false;
        }
    }
    return true;
}
} // namespace

std::optional<TitleDir> parse_title_dir(std::string_view name) {
    if (name.size() < 19 || name[16] != '_' || (name[17] != 'v' && name[17] != 'V')) {
        return std::nullopt;
    }
    TitleDir title;
    if (!hex16(name.substr(0, 16), title.title_id)) {
        return std::nullopt;
    }
    uint64_t version = 0;
    for (const char c : name.substr(18)) {
        if (c < '0' || c > '9' || version > 0xFFFFFFFFull) {
            return std::nullopt;
        }
        version = version * 10 + static_cast<uint64_t>(c - '0');
    }
    if (version > 0xFFFFFFFFull) {
        return std::nullopt;
    }
    title.dir = std::string(name);
    title.version = static_cast<uint32_t>(version);
    return title;
}

std::vector<std::string> pick_layers(const std::vector<TitleDir>& titles,
                                     const std::string& title_override,
                                     bool overlay_update) {
    const TitleDir* base = nullptr;
    if (!title_override.empty()) {
        for (const auto& t : titles) {
            if (lower(t.dir) == lower(title_override)) {
                base = &t;
            }
        }
        if (!base) {
            return {};
        }
    } else {
        for (const auto& t : titles) {
            if ((t.title_id >> 32) == 0x00050000u &&
                (!base || t.title_id < base->title_id ||
                 (t.title_id == base->title_id && t.version > base->version))) {
                base = &t;
            }
        }
        if (!base && !titles.empty()) {
            base = &titles.front();
        }
    }
    if (!base) {
        return {};
    }
    std::vector<std::string> layers;
    if (overlay_update && (base->title_id >> 32) == 0x00050000u) {
        const TitleDir* update = nullptr;
        for (const auto& t : titles) {
            if ((t.title_id >> 32) == 0x0005000Eu &&
                (t.title_id & 0xFFFFFFFFu) == (base->title_id & 0xFFFFFFFFu) &&
                (!update || t.version > update->version)) {
                update = &t;
            }
        }
        if (update) {
            layers.push_back(update->dir);
        }
    }
    layers.push_back(base->dir);
    return layers;
}

bool is_wua_file(const std::filesystem::path& path) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) {
        return false;
    }
    return lower(path.extension().string()) == ".wua";
}

#ifndef NWIIU_HAVE_ZSTD
std::optional<std::filesystem::path> extract_main_rpx(const std::filesystem::path&,
                                                      std::string* error) {
    if (error) {
        *error = "built without zstd: .wua archives are not supported";
    }
    return std::nullopt;
}
bool supported() { return false; }
std::shared_ptr<Archive> Archive::open(const std::filesystem::path&, const std::string&,
                                       std::string* error, bool) {
    if (error) {
        *error = "built without zstd: .wua archives are not supported";
    }
    return nullptr;
}
Archive::~Archive() = default;
std::optional<Node> Archive::find(std::string_view, std::string*) { return std::nullopt; }
std::optional<std::vector<Entry>> Archive::list(std::string_view) { return std::nullopt; }
uint64_t Archive::read(const Node&, uint64_t, uint64_t, void*) { return 0; }
std::unique_ptr<std::streambuf> Archive::open_file(std::string_view) { return nullptr; }
std::optional<std::vector<uint8_t>> Archive::read_all(std::string_view) { return std::nullopt; }
bool Archive::verify_integrity(const std::filesystem::path&, std::string* error) {
    if (error) {
        *error = "built without zstd";
    }
    return false;
}
#else
bool supported() { return true; }

Archive::~Archive() = default;

std::shared_ptr<Archive> Archive::open(const std::filesystem::path& path,
                                       const std::string& title_override,
                                       std::string* error, bool overlay_update) {
    const auto fail = [&](std::string message) -> std::shared_ptr<Archive> {
        if (error) {
            *error = std::move(message);
        }
        return nullptr;
    };
    std::unique_ptr<ZArchiveReader> reader(ZArchiveReader::OpenFromFile(path));
    if (!reader) {
        return fail("not a valid ZArchive file: " + path.string());
    }
    std::shared_ptr<Archive> archive(new Archive());
    archive->path_ = path;
    const auto root = reader->LookUp("", false, true);
    const uint32_t count = reader->GetDirEntryCount(root);
    for (uint32_t index = 0; index < count; ++index) {
        ZArchiveReader::DirEntry entry;
        if (!reader->GetDirEntry(root, index, entry) || !entry.isDirectory) {
            continue;
        }
        if (auto title = parse_title_dir(entry.name)) {
            archive->titles_.push_back(std::move(*title));
        }
    }
    if (archive->titles_.empty()) {
        return fail("no <titleID>_v<version> folder in " + path.string());
    }
    archive->layers_ = pick_layers(archive->titles_, title_override, overlay_update);
    if (archive->layers_.empty()) {
        return fail("title folder not found: " + title_override);
    }
    archive->reader_ = std::move(reader);
    return archive;
}

std::optional<Archive::Resolved> Archive::resolve_in_layer(size_t layer,
                                                           std::string_view relative) {
    std::vector<std::string> parts;
    if (!split_path(relative, parts)) {
        return std::nullopt;
    }
    std::vector<std::string> canonical{layers_[layer]};
    auto handle = reader_->LookUp(canonical.front(), false, true);
    if (handle == ZARCHIVE_INVALID_NODE) {
        return std::nullopt;
    }
    for (const auto& part : parts) {
        if (!reader_->IsDirectory(handle)) {
            return std::nullopt;
        }
        const auto count = reader_->GetDirEntryCount(handle);
        std::optional<std::string> actual;
        for (uint32_t index = 0; index < count; ++index) {
            ZArchiveReader::DirEntry entry;
            if (reader_->GetDirEntry(handle, index, entry) && lower(entry.name) == lower(part)) {
                actual = std::string(entry.name);
                break;
            }
        }
        if (!actual) {
            return std::nullopt;
        }
        canonical.push_back(*actual);
        handle = reader_->LookUp(join(canonical));
        if (handle == ZARCHIVE_INVALID_NODE) {
            return std::nullopt;
        }
    }
    Resolved result;
    result.layer = layer;
    canonical.erase(canonical.begin());
    result.canonical = join(canonical);
    result.node.handle = handle;
    result.node.is_dir = reader_->IsDirectory(handle);
    result.node.size = result.node.is_dir ? 0 : reader_->GetFileSize(handle);
    return result;
}

std::optional<Archive::Resolved> Archive::resolve_locked(std::string_view relative) {
    const auto key = lower(relative);
    if (const auto hit = cache_.find(key); hit != cache_.end()) {
        return hit->second;
    }
    std::optional<Resolved> found;
    for (size_t layer = 0; layer < layers_.size() && !found; ++layer) {
        found = resolve_in_layer(layer, relative);
    }
    if (cache_.size() > 65536) {
        cache_.clear();
    }
    cache_.emplace(key, found);
    return found;
}

std::optional<Node> Archive::find(std::string_view relative, std::string* canonical) {
    std::lock_guard lock(mutex_);
    const auto found = resolve_locked(relative);
    if (!found) {
        return std::nullopt;
    }
    if (canonical) {
        *canonical = found->canonical;
    }
    return found->node;
}

std::optional<std::vector<Entry>> Archive::list(std::string_view relative) {
    std::lock_guard lock(mutex_);
    std::vector<Entry> entries;
    bool any_dir = false;
    for (size_t layer = 0; layer < layers_.size(); ++layer) {
        const auto found = resolve_in_layer(layer, relative);
        if (!found || !found->node.is_dir) {
            continue;
        }
        any_dir = true;
        const auto count = reader_->GetDirEntryCount(found->node.handle);
        for (uint32_t index = 0; index < count; ++index) {
            ZArchiveReader::DirEntry entry;
            if (!reader_->GetDirEntry(found->node.handle, index, entry)) {
                continue;
            }
            const bool dup = std::any_of(entries.begin(), entries.end(), [&](const Entry& e) {
                return lower(e.name) == lower(entry.name);
            });
            if (dup) {
                continue; // higher layer (update) already provided it
            }
            entries.push_back({std::string(entry.name), entry.isDirectory,
                               entry.isFile ? entry.size : 0});
        }
    }
    if (!any_dir) {
        return std::nullopt;
    }
    std::sort(entries.begin(), entries.end(),
              [](const Entry& a, const Entry& b) { return a.name < b.name; });
    return entries;
}

uint64_t Archive::read(const Node& node, uint64_t offset, uint64_t length, void* out) {
    if (node.is_dir || length == 0) {
        return 0;
    }
    const uint64_t want = offset >= node.size ? 0 : std::min(length, node.size - offset);
    if (want == 0) {
        return 0;
    }
    const uint64_t got = reader_->ReadFromFile(node.handle, offset, want, out);
    if (got != want) {
        std::lock_guard lock(mutex_);
        if (read_errors_++ == 0) {
            std::fprintf(stderr, "WUA read error: %s offset=%llu len=%llu (corrupt or truncated archive)\n",
                         path_.string().c_str(), static_cast<unsigned long long>(offset),
                         static_cast<unsigned long long>(want));
        }
        return 0;
    }
    return got;
}

std::optional<std::vector<uint8_t>> Archive::read_all(std::string_view relative) {
    const auto node = find(relative);
    if (!node || node->is_dir) {
        return std::nullopt;
    }
    std::vector<uint8_t> data(node->size);
    if (node->size != 0 && read(*node, 0, node->size, data.data()) != node->size) {
        return std::nullopt;
    }
    return data;
}

// Seekable read-only streambuf over one archive file (std::fstream's buffer is
// replaced by it so every FS read path keeps using seekg/read/gcount).
class FileBuf : public std::streambuf {
public:
    FileBuf(std::shared_ptr<Archive> archive, Node node)
        : archive_(std::move(archive)), node_(node), buffer_(64 * 1024) {
        setg(buffer_.data(), buffer_.data(), buffer_.data());
    }

protected:
    int_type underflow() override {
        if (gptr() < egptr()) {
            return traits_type::to_int_type(*gptr());
        }
        const uint64_t start = tell();
        if (start >= node_.size) {
            return traits_type::eof();
        }
        const uint64_t want = std::min<uint64_t>(buffer_.size(), node_.size - start);
        const uint64_t got = archive_->read(node_, start, want, buffer_.data());
        if (got == 0) {
            return traits_type::eof();
        }
        buffer_start_ = start;
        setg(buffer_.data(), buffer_.data(), buffer_.data() + got);
        return traits_type::to_int_type(*gptr());
    }

    std::streamsize xsgetn(char* out, std::streamsize count) override {
        std::streamsize done = 0;
        while (done < count) {
            const auto avail = static_cast<std::streamsize>(egptr() - gptr());
            if (avail > 0) {
                const auto take = std::min(avail, count - done);
                std::memcpy(out + done, gptr(), static_cast<size_t>(take));
                gbump(static_cast<int>(take));
                done += take;
                continue;
            }
            const uint64_t pos = tell();
            if (pos >= node_.size) {
                break;
            }
            const uint64_t rest = static_cast<uint64_t>(count - done);
            if (rest >= buffer_.size()) {
                const uint64_t want = std::min<uint64_t>(rest, node_.size - pos);
                const uint64_t got = archive_->read(node_, pos, want, out + done);
                if (got == 0) {
                    break;
                }
                done += static_cast<std::streamsize>(got);
                buffer_start_ = pos + got;
                setg(buffer_.data(), buffer_.data(), buffer_.data());
                continue;
            }
            if (underflow() == traits_type::eof()) {
                break;
            }
        }
        return done;
    }

    pos_type seekoff(off_type offset, std::ios_base::seekdir dir,
                     std::ios_base::openmode which) override {
        if (!(which & std::ios_base::in)) {
            return pos_type(off_type(-1));
        }
        int64_t base = 0;
        if (dir == std::ios_base::cur) {
            base = static_cast<int64_t>(tell());
        } else if (dir == std::ios_base::end) {
            base = static_cast<int64_t>(node_.size);
        }
        const int64_t target = base + offset;
        if (target < 0) {
            return pos_type(off_type(-1));
        }
        const auto window_start = buffer_start_;
        const auto window_end = buffer_start_ + static_cast<uint64_t>(egptr() - eback());
        if (static_cast<uint64_t>(target) >= window_start &&
            static_cast<uint64_t>(target) <= window_end && egptr() != eback()) {
            setg(eback(), eback() + (static_cast<uint64_t>(target) - window_start), egptr());
        } else {
            buffer_start_ = static_cast<uint64_t>(target);
            setg(buffer_.data(), buffer_.data(), buffer_.data());
        }
        return pos_type(off_type(target));
    }

    pos_type seekpos(pos_type position, std::ios_base::openmode which) override {
        return seekoff(off_type(position), std::ios_base::beg, which);
    }

    std::streamsize showmanyc() override {
        const uint64_t pos = tell();
        return pos >= node_.size ? -1 : static_cast<std::streamsize>(node_.size - pos);
    }

private:
    uint64_t tell() const {
        return buffer_start_ + static_cast<uint64_t>(gptr() - eback());
    }
    std::shared_ptr<Archive> archive_;
    Node node_;
    std::vector<char> buffer_;
    uint64_t buffer_start_{};
};

std::unique_ptr<std::streambuf> Archive::open_file(std::string_view relative) {
    const auto node = find(relative);
    if (!node || node->is_dir) {
        return nullptr;
    }
    return std::make_unique<FileBuf>(shared_from_this(), *node);
}

std::optional<std::filesystem::path> extract_main_rpx(
    const std::filesystem::path& wua_file, std::string* error) {
    const auto fail = [&](std::string message) -> std::optional<std::filesystem::path> {
        if (error) {
            *error = std::move(message);
        }
        return std::nullopt;
    };
    const char* title = std::getenv("NWIIU_WUA_TITLE");
    auto archive = Archive::open(wua_file, title ? title : "", error);
    if (!archive) {
        return std::nullopt;
    }
    const auto code = archive->list("code");
    if (!code) {
        return fail("no code/ folder in the selected title of " + wua_file.string());
    }
    std::vector<std::string> rpx;
    for (const auto& entry : *code) {
        if (!entry.is_dir && lower(std::filesystem::path(entry.name).extension().string()) == ".rpx") {
            rpx.push_back(entry.name);
        }
    }
    if (rpx.empty()) {
        return fail("no .rpx in code/ of " + wua_file.string());
    }
    std::string chosen = rpx.front();   // listing is sorted by name
    if (const char* want = std::getenv("NWIIU_WUA_RPX")) {
        const auto hit = std::find_if(rpx.begin(), rpx.end(),
                                      [&](const std::string& n) { return lower(n) == lower(want); });
        if (hit == rpx.end()) {
            return fail(std::string("NWIIU_WUA_RPX not found: ") + want);
        }
        chosen = *hit;
    }
    const auto bytes = archive->read_all("code/" + chosen);
    if (!bytes) {
        return fail("cannot read code/" + chosen);
    }
    std::error_code ec;
    const char* cache_env = std::getenv("NWIIU_WUA_CACHE");
    auto dir = cache_env && *cache_env ? std::filesystem::path(cache_env)
                                       : std::filesystem::temp_directory_path(ec) / "nwiiu-wua-cache";
    // content-addressed by archive identity (size + mtime) and selected layer
    const auto stamp = std::to_string(static_cast<unsigned long long>(std::filesystem::file_size(wua_file, ec))) + "-" +
                       std::to_string(static_cast<long long>(
                           std::filesystem::last_write_time(wua_file, ec).time_since_epoch().count())) +
                       "-" + archive->layers().front();
    dir /= stamp;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        return fail("cannot create " + dir.string() + ": " + ec.message());
    }
    const auto out = dir / chosen;
    if (std::filesystem::exists(out, ec) && std::filesystem::file_size(out, ec) == bytes->size()) {
        return out;
    }
    const auto tmp = dir / (chosen + ".part");
    {
        std::ofstream file(tmp, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(bytes->data()), static_cast<std::streamsize>(bytes->size()));
        if (!file) {
            return fail("cannot write " + tmp.string());
        }
    }
    std::filesystem::rename(tmp, out, ec);
    if (ec) {
        return fail("cannot place " + out.string() + ": " + ec.message());
    }
    return out;
}

bool Archive::verify_integrity(const std::filesystem::path& path, std::string* error) {
    const auto fail = [&](std::string message) {
        if (error) {
            *error = std::move(message);
        }
        return false;
    };
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return fail("cannot open " + path.string());
    }
    in.seekg(0, std::ios::end);
    const auto size = static_cast<uint64_t>(in.tellg());
    constexpr uint64_t kFooter = sizeof(_ZARCHIVE::Footer);
    if (size <= kFooter) {
        return fail("file too small");
    }
    in.seekg(0);
    uint8_t digest[32];
    Sha_256 ctx;
    sha_256_init(&ctx, digest);
    std::vector<char> chunk(1 << 20);
    uint64_t done = 0;
    const uint64_t hash_at = size - kFooter + 16 * 6;   // Footer::integrityHash
    uint8_t stored[32]{};
    while (done < size) {
        const auto want = static_cast<std::streamsize>(std::min<uint64_t>(chunk.size(), size - done));
        in.read(chunk.data(), want);
        if (in.gcount() != want) {
            return fail("short read");
        }
        // capture + zero the stored hash if this chunk covers it
        const uint64_t chunk_end = done + static_cast<uint64_t>(want);
        for (uint64_t at = std::max(done, hash_at); at < std::min(chunk_end, hash_at + 32); ++at) {
            stored[at - hash_at] = static_cast<uint8_t>(chunk[at - done]);
            chunk[at - done] = 0;
        }
        sha_256_write(&ctx, chunk.data(), static_cast<size_t>(want));
        done = chunk_end;
    }
    sha_256_close(&ctx);
    if (std::memcmp(digest, stored, 32) != 0) {
        return fail("integrity hash mismatch (archive corrupt)");
    }
    return true;
}
#endif
} // namespace nwii::runtime::wua
