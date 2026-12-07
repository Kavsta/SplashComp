#include "runtime/dsu_controller.h"

#include <bit>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#if defined(__APPLE__) || defined(__unix__)
#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <zlib.h>
#endif

namespace nwii::runtime {

#if defined(__APPLE__) || defined(__unix__)
namespace {
using namespace std::chrono_literals;
constexpr uint32_t kPadData = 0x100002;
constexpr uint16_t kVersion = 1001;
constexpr uint16_t kPort = 26760;
constexpr size_t kPacketSize = 100;

uint32_t read_u16(const uint8_t* bytes) {
    return bytes[0] | (uint32_t{bytes[1]} << 8);
}

uint32_t read_u32(const uint8_t* bytes) {
    return read_u16(bytes) | (read_u16(bytes + 2) << 16);
}

void write_u32(uint8_t* bytes, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) bytes[i] = static_cast<uint8_t>(value >> (i * 8));
}

bool server_address(std::string_view endpoint, sockaddr_in& address) {
    uint16_t port = kPort;
    const auto separator = endpoint.find(':');
    if (separator != std::string_view::npos) {
        const auto port_string = endpoint.substr(separator + 1);
        const auto end = port_string.data() + port_string.size();
        const auto result = std::from_chars(port_string.data(), end, port);
        if (result.ec != std::errc{} || result.ptr != end || port == 0) return false;
    }
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    const std::string ip(endpoint.substr(0, separator));
    return inet_pton(AF_INET, ip.c_str(), &address.sin_addr) == 1;
}

bool valid_packet(std::array<uint8_t, kPacketSize + 1>& packet, ssize_t size) {
    if (size != kPacketSize || std::memcmp(packet.data(), "DSUS", 4) != 0 ||
        read_u16(packet.data() + 4) != kVersion ||
        read_u16(packet.data() + 6) != kPacketSize - 16 ||
        read_u32(packet.data() + 16) != kPadData || packet[20] != 0 ||
        packet[21] != 2 || packet[31] != 1) return false;
    const uint32_t checksum = read_u32(packet.data() + 8);
    write_u32(packet.data() + 8, 0);
    return crc32(0, packet.data(), kPacketSize) == checksum;
}

VpadInput decode(const uint8_t* packet) {
    using namespace vpad_button;
    // DSU orders the face buttons by physical position. RWUG uses Wii U labels.
    constexpr std::array<uint32_t, 8> low{minus, stick_l, stick_r, plus, up, right, down, left};
    constexpr std::array<uint32_t, 8> high{zl, zr, l, r, x, a, b, y};
    VpadInput state;
    for (unsigned bit = 0; bit < low.size(); ++bit) {
        if (packet[36] & (1u << bit)) state.buttons |= low[bit];
        if (packet[37] & (1u << bit)) state.buttons |= high[bit];
    }
    if (packet[38] != 0) state.buttons |= home;
    for (unsigned i = 0; i < state.sticks.size(); ++i) {
        state.sticks[i] = (static_cast<int>(packet[40 + i]) - 127) / 127.0f;
    }
    normalize_vpad_sticks(state.sticks, 0.04f);

    // RWUG sends calibrated 854x480 touch coordinates and converts motion to
    // DSU orientation and units. Convert them back to Cafe VPAD conventions.
    const uint32_t x = std::min(read_u16(packet + 58), 853u);
    const uint32_t y = std::min(read_u16(packet + 60), 479u);
    state.touch = {static_cast<uint16_t>((x * 4095 + 426) / 853),
                   static_cast<uint16_t>(4095 - (y * 4094 + 239) / 479),
                   packet[56] != 0};
    for (unsigned i = 0; i < 3; ++i) {
        const float acceleration = std::bit_cast<float>(read_u32(packet + 76 + 4 * i));
        const float gyro = std::bit_cast<float>(read_u32(packet + 88 + 4 * i));
        if (std::isfinite(acceleration) && std::abs(acceleration) <= 32.0f) {
            state.acceleration[i] = i == 1 ? acceleration : -acceleration;
        }
        if (std::isfinite(gyro) && std::abs(gyro) <= 4000.0f) {
            state.gyro[i] = gyro / (i == 2 ? 360.0f : -360.0f);
        }
    }
    return state;
}
} // namespace

DsuController::~DsuController() {
    if (socket_ >= 0) ::close(socket_);
}

void DsuController::initialize(const char* endpoint) {
    if (!endpoint || !*endpoint) return;
    sockaddr_in address{};
    if (!server_address(endpoint, address)) {
        std::fprintf(stderr, "CONTROLLER expected a Wii U IPv4 address in NWIIU_DSU_SERVER\n");
        return;
    }
    socket_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket_ < 0 || fcntl(socket_, F_SETFL, O_NONBLOCK) < 0 ||
        fcntl(socket_, F_SETFD, FD_CLOEXEC) < 0 ||
        ::connect(socket_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) < 0) {
        std::perror("CONTROLLER could not open DSU socket");
        if (socket_ >= 0) ::close(socket_);
        socket_ = -1;
        return;
    }
    client_id_ = static_cast<uint32_t>(Clock::now().time_since_epoch().count()) ^
                 static_cast<uint32_t>(getpid());
    std::fprintf(stderr, "CONTROLLER listening for RWUG at %s\n", endpoint);
}

VpadInput DsuController::read() {
    if (socket_ < 0) return {};
    const auto now = Clock::now();
    if (now >= next_request_) {
        std::array<uint8_t, 28> request{'D', 'S', 'U', 'C', 0xE9, 0x03, 12, 0};
        write_u32(request.data() + 12, client_id_);
        write_u32(request.data() + 16, kPadData);
        request[20] = 1; // Subscribe by slot ID, with slot 0 in byte 21.
        write_u32(request.data() + 8, static_cast<uint32_t>(crc32(0, request.data(), request.size())));
        ::send(socket_, request.data(), request.size(), 0);
        next_request_ = now + 1s;
    }
    if (last_packet_ != Clock::time_point{} && now - last_packet_ > 500ms) {
        state_ = {};
        last_packet_ = {};
        std::fprintf(stderr, "CONTROLLER RWUG timed out\n");
    }

    for (int i = 0; i < 64; ++i) {
        std::array<uint8_t, kPacketSize + 1> packet;
        const auto size = ::recv(socket_, packet.data(), packet.size(), 0);
        if (size < 0) break;
        if (!valid_packet(packet, size)) continue;
        const auto sequence = read_u32(packet.data() + 32);
        if (last_packet_ == Clock::time_point{}) {
            std::fprintf(stderr, "CONTROLLER RWUG connected\n");
        } else if (sequence == sequence_ || sequence - sequence_ >= 0x80000000u) {
            continue;
        }
        state_ = decode(packet.data());
        sequence_ = sequence;
        last_packet_ = now;
    }
    return state_;
}

#else

DsuController::~DsuController() = default;
void DsuController::initialize(const char* endpoint) {
    if (endpoint && *endpoint) std::fprintf(stderr, "CONTROLLER RWUG requires macOS or Unix\n");
}
VpadInput DsuController::read() { return {}; }

#endif
} // namespace nwii::runtime
