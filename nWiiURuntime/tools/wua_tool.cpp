// nwiiu_wua: inspect and verify Wii U .wua (ZArchive) files with the same reader
// the runtime uses. Generic tool, no game content.
//
//   nwiiu_wua info   <file.wua>                 titles, layers, integrity hash
//   nwiiu_wua verify <file.wua>                 whole-archive SHA-256 check
//   nwiiu_wua ls     <file.wua> [path]          merged (update over base) listing
//   nwiiu_wua cat    <file.wua> <path>          file bytes to stdout
//   nwiiu_wua extract-rpx <file.wua>           cache the selected RPX and print its path
//   nwiiu_wua sha256 <file.wua> <title-dir>     "<sha256>  ./<rel>" per file of ONE
//                                               title folder (no overlay), sorted by
//                                               path bytes; compare with
//                                               (cd folder && find . -type f | LC_ALL=C sort | xargs shasum -a 256)
#include "runtime/wua_vfs.h"

extern "C" {
#include "sha_256.h"
}

#include <algorithm>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

using nwii::runtime::wua::Archive;

namespace {
void walk(Archive& archive, const std::string& dir, std::vector<std::string>& files) {
    const auto listing = archive.list(dir);
    if (!listing) {
        return;
    }
    for (const auto& entry : *listing) {
        const auto path = dir.empty() ? entry.name : dir + "/" + entry.name;
        if (entry.is_dir) {
            walk(archive, path, files);
        } else {
            files.push_back(path);
        }
    }
}

std::string hex(const uint8_t* d) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 32; ++i) {
        out += digits[d[i] >> 4];
        out += digits[d[i] & 15];
    }
    return out;
}

int fail(const std::string& message) {
    std::cerr << "nwiiu_wua: " << message << '\n';
    return 2;
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        return fail("usage: nwiiu_wua info|verify|ls|cat|sha256|extract-rpx <file.wua> [arg]");
    }
    const std::string cmd = argv[1];
    const std::filesystem::path file = argv[2];
    std::string error;
    if (cmd == "extract-rpx") {
        if (argc != 3) {
            return fail("usage: nwiiu_wua extract-rpx <file.wua>");
        }
        const auto rpx = nwii::runtime::wua::extract_main_rpx(file, &error);
        if (!rpx) {
            return fail(error);
        }
        std::cout << rpx->string() << '\n';
        return 0;
    }
    if (cmd == "verify") {
        if (!Archive::verify_integrity(file, &error)) {
            return fail("INTEGRITY FAIL: " + error);
        }
        std::cout << "integrity ok " << file.string() << '\n';
        return 0;
    }
    const std::string arg = argc > 3 ? argv[3] : "";
    auto archive = Archive::open(file, cmd == "sha256" ? arg : "", &error, cmd != "sha256");
    if (!archive) {
        return fail(error);
    }
    if (cmd == "info") {
        std::cout << "file " << file.string() << " bytes " << std::filesystem::file_size(file) << '\n';
        for (const auto& t : archive->titles()) {
            std::cout << "title " << t.dir << " id=" << std::hex << t.title_id << std::dec
                      << " version=" << t.version << '\n';
        }
        for (const auto& l : archive->layers()) {
            std::cout << "layer " << l << '\n';
        }
        std::string verr;
        std::cout << "integrity " << (Archive::verify_integrity(file, &verr) ? "ok" : "FAIL " + verr) << '\n';
        return 0;
    }
    if (cmd == "ls") {
        const auto listing = archive->list(arg);
        if (!listing) {
            return fail("not a directory: " + arg);
        }
        for (const auto& e : *listing) {
            std::cout << (e.is_dir ? "d " : "f ") << e.size << ' ' << e.name << '\n';
        }
        return 0;
    }
    if (cmd == "cat") {
        const auto data = archive->read_all(arg);
        if (!data) {
            return fail("cannot read " + arg);
        }
        std::fwrite(data->data(), 1, data->size(), stdout);
        return 0;
    }
    if (cmd == "sha256") {
        if (arg.empty()) {
            return fail("sha256 needs a title folder name");
        }
        std::vector<std::string> files;
        walk(*archive, "", files);
        std::sort(files.begin(), files.end());
        std::vector<char> buffer(1 << 20);
        for (const auto& rel : files) {
            const auto node = archive->find(rel);
            if (!node) {
                return fail("vanished: " + rel);
            }
            uint8_t digest[32];
            Sha_256 ctx;
            sha_256_init(&ctx, digest);
            uint64_t done = 0;
            while (done < node->size) {
                const auto want = std::min<uint64_t>(buffer.size(), node->size - done);
                if (archive->read(*node, done, want, buffer.data()) != want) {
                    return fail("READ ERROR in " + rel);
                }
                sha_256_write(&ctx, buffer.data(), static_cast<size_t>(want));
                done += want;
            }
            sha_256_close(&ctx);
            std::cout << hex(digest) << "  ./" << rel << '\n';
        }
        return 0;
    }
    return fail("unknown command " + cmd);
}
