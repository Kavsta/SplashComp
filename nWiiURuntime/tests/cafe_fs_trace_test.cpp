// NWIIU_FS_TRACE gate test. Run twice from CMake: arg "on" sets the env var
// before the first FS call, arg "off" leaves it unset (the lookup is cached per
// call site, so each mode needs its own process). stderr goes to a temp file.
#include "runtime/cafe_filesystem.h"
#include "runtime/cafe_runtime.h"
#include "runtime/executor.h"
#include "test_support.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

namespace {
using nwii::runtime::CPUContext;
using nwii::runtime::CafeFilesystem;
using nwii::runtime::CafeRuntime;
using nwii::runtime::ExecutionImage;
using nwii::runtime::Executor;

constexpr uint32_t kReturn = 0x02000000;
constexpr uint32_t kImportBase = 0xC0007000;
constexpr uint32_t kData = 0x10000000;
constexpr uint32_t kClient = kData;
constexpr uint32_t kCmd = kData + 0x4000;
constexpr uint32_t kPath = kData + 0x7000;
constexpr uint32_t kMode = kData + 0x7400;
constexpr uint32_t kHandle = kData + 0x7500;
constexpr uint32_t kStat = kData + 0x7800;
constexpr uint32_t kAll = 0xFFFFFFFF;

constexpr std::array<std::string_view, 9> kNames{
    "FSInit", "FSInitCmdBlock", "FSAddClient", "FSGetStat", "SAVEInit",
    "SAVEInitSaveDir", "SAVEOpenFile", "SAVEOpenDir", "FSShutdown"};

bool is_save(std::string_view n) { return n.starts_with("SAVE"); }

struct Fixture {
    Fixture(const std::filesystem::path& title,
            const std::filesystem::path& save)
        : image(make_image()), filesystem(image, title, save), runtime(image),
          executor(image) {
        filesystem.register_handlers(runtime);
        runtime.register_imports(executor);
    }
    static ExecutionImage make_image() {
        ExecutionImage image;
        constexpr std::array<uint8_t, 4> branch{0x48, 0, 0, 0};
        image.memory.map(kReturn, 4, {true, false, true}, branch);
        image.memory.map(kData, 0x10000, {true, true, false});
        for (size_t i = 0; i < kNames.size(); ++i) {
            image.imports.emplace(
                kImportBase + static_cast<uint32_t>(i * 4),
                nwii::runtime::ImportTarget{
                    is_save(kNames[i]) ? "nn_save" : "coreinit",
                    std::string{kNames[i]}});
        }
        return image;
    }
    int32_t call(std::string_view name,
                 std::initializer_list<uint32_t> args = {}) {
        uint32_t address = 0;
        for (size_t i = 0; i < kNames.size(); ++i)
            if (kNames[i] == name)
                address = kImportBase + static_cast<uint32_t>(i * 4);
        CPUContext cpu;
        cpu.pc = address;
        cpu.lr = kReturn;
        size_t r = 3;
        for (auto a : args) cpu.gpr[r++] = a;
        executor.run(cpu, 1);
        return static_cast<int32_t>(cpu.gpr[3]);
    }
    void string(uint32_t at, std::string_view v) {
        for (size_t i = 0; i < v.size(); ++i)
            image.memory.write8(at + static_cast<uint32_t>(i),
                                static_cast<uint8_t>(v[i]), 0);
        image.memory.write8(at + static_cast<uint32_t>(v.size()), 0, 0);
    }
    ExecutionImage image;
    CafeFilesystem filesystem;
    CafeRuntime runtime;
    Executor executor;
};
} // namespace

int main(int argc, char** argv) {
    const bool on = argc > 1 && std::string_view(argv[1]) == "on";
    if (on) setenv("NWIIU_FS_TRACE", "1", 1);
    else unsetenv("NWIIU_FS_TRACE");

    const auto nonce =
        std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = std::filesystem::temp_directory_path() /
                      ("nwiiu-fs-trace-" + std::to_string(nonce));
    std::filesystem::create_directories(root / "title" / "content");
    std::filesystem::create_directories(root / "save");
    const auto log = root / "stderr.txt";
    std::fflush(stderr);
    std::freopen(log.string().c_str(), "w", stderr);

    int32_t open_file = 0, open_dir = 0, stat = 0;
    {
        Fixture f(root / "title", root / "save");
        f.call("FSInit");
        f.call("FSInitCmdBlock", {kCmd});
        f.call("FSAddClient", {kClient, kAll});
        f.call("SAVEInit");
        f.call("SAVEInitSaveDir", {1});
        f.string(kPath, "missing.bin");
        f.string(kMode, "r");
        open_file = f.call("SAVEOpenFile", {kClient, kCmd, 1, kPath, kMode,
                                            kHandle, kAll});
        f.string(kPath, "missing_dir");
        open_dir = f.call("SAVEOpenDir", {kClient, kCmd, 1, kPath, kHandle,
                                          kAll});
        f.string(kPath, "/vol/content/nope.bin");
        stat = f.call("FSGetStat", {kClient, kCmd, kPath, kStat, kAll});
    }
    std::fflush(stderr);
    std::fclose(stderr);
    std::ifstream in(log);
    const std::string text{std::istreambuf_iterator<char>{in},
                           std::istreambuf_iterator<char>{}};
    std::error_code ec;
    std::filesystem::remove_all(root, ec);

    // Return values are identical with and without the trace gate.
    test::require(open_file == -6, "SAVEOpenFile of a missing file = -6");
    test::require(open_dir != 0, "SAVEOpenDir of a missing dir fails");
    test::require(stat != 0, "FSGetStat of a missing path fails");
    const bool has_open =
        text.find("SAVEOPEN result=-6 slot=1 path=missing.bin mode=r") !=
        std::string::npos;
    const bool has_dir = text.find("SAVEOPENDIR result=") != std::string::npos;
    const bool has_err = text.find("FSERROR client=") != std::string::npos;
    if (on) {
        test::require(has_open, "trace on: SAVEOPEN line");
        test::require(has_dir, "trace on: SAVEOPENDIR line");
        test::require(has_err, "trace on: FSERROR line");
    } else {
        test::require(!has_open && !has_dir && !has_err &&
                          text.find("SAVEOPEN") == std::string::npos &&
                          text.find("FSERROR") == std::string::npos,
                      "trace off: no SAVEOPEN/SAVEOPENDIR/FSERROR lines");
    }
    return 0;
}
