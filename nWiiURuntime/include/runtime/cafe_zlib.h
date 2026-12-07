#pragma once

#include <cstdint>
#include <map>
#include <memory>

namespace nwii::runtime {
class CafeRuntime;
class ExecutionImage;
class GuestMemory;

// zlib125 (inflateInit2_ / inflate / inflateEnd): the guest z_stream is the
// 32-bit big-endian layout (14 words, 0x38 bytes); the work is done by the
// host zlib on a host z_stream kept per guest stream address.
class CafeZlib {
public:
    static constexpr uint32_t kStreamSize = 0x38;
    explicit CafeZlib(ExecutionImage& image);
    ~CafeZlib();
    CafeZlib(const CafeZlib&) = delete;
    CafeZlib& operator=(const CafeZlib&) = delete;
    CafeZlib(CafeZlib&&) = delete;
    CafeZlib& operator=(CafeZlib&&) = delete;

    void register_handlers(CafeRuntime& runtime);
    size_t open_streams() const { return streams_.size(); }

private:
    struct Stream;
    GuestMemory& memory_;
    std::map<uint32_t, std::unique_ptr<Stream>> streams_;
};
} // namespace nwii::runtime
