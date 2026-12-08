// pm33: DsuController (upstream c659634, RWUG Client in DSU mode) end to end over loopback UDP.
// A fake DSU server on 127.0.0.1 answers the controller's subscription with crafted pad-data
// packets (synthetic values, no device): decoding, checksum/version/slot checks, sequence order,
// a 1 kHz burst (newest state wins, button + stick of one packet seen together) and the timeout.
#include "runtime/dsu_controller.h"
#include "test_support.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

using namespace nwii::runtime;
using namespace std::chrono_literals;

namespace {

uint32_t crc32_of(const uint8_t* data, size_t size) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}
void put16(uint8_t* p, uint32_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
void put32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i)); }
uint32_t get32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }

struct Pad {
    uint8_t buttons1{}, buttons2{}, home{};
    std::array<uint8_t, 4> sticks{127, 127, 127, 127};
    bool touch{};
    uint16_t touch_x{}, touch_y{};
    std::array<float, 3> accel{}, gyro{};
};

// 100-byte DSU "pad data" message for slot 0 (layout as DsuController reads it).
std::array<uint8_t, 100> packet(const Pad& pad, uint32_t sequence, uint16_t version = 1001,
                                bool good_crc = true, uint8_t slot = 0) {
    std::array<uint8_t, 100> p{};
    std::memcpy(p.data(), "DSUS", 4);
    put16(&p[4], version);
    put16(&p[6], 100 - 16);
    put32(&p[12], 0x5EED);           // server id
    put32(&p[16], 0x100002);         // pad data
    p[20] = slot;
    p[21] = 2;                       // slot state: connected
    p[31] = 1;                       // connected
    put32(&p[32], sequence);
    p[36] = pad.buttons1;
    p[37] = pad.buttons2;
    p[38] = pad.home;
    for (int i = 0; i < 4; ++i) p[40 + i] = pad.sticks[i];
    p[56] = pad.touch ? 1 : 0;
    put16(&p[58], pad.touch_x);
    put16(&p[60], pad.touch_y);
    for (int i = 0; i < 3; ++i) {
        put32(&p[76 + 4 * i], std::bit_cast<uint32_t>(pad.accel[i]));
        put32(&p[88 + 4 * i], std::bit_cast<uint32_t>(pad.gyro[i]));
    }
    put32(&p[8], good_crc ? crc32_of(p.data(), p.size()) : 0xBAD0BAD0u);
    return p;
}

struct Server {
    int fd{-1};
    uint16_t port{};
    sockaddr_in client{};
    bool have_client{};
    Server() {
        fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        test::require(fd >= 0 && ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0,
                      "loopback DSU server bound");
        socklen_t n = sizeof a;
        ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &n);
        port = ntohs(a.sin_port);
        timeval tv{2, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    }
    ~Server() { if (fd >= 0) ::close(fd); }
    // the controller's subscription request (sent from its first read())
    std::array<uint8_t, 64> request(ssize_t& size) {
        std::array<uint8_t, 64> r{};
        socklen_t n = sizeof client;
        size = ::recvfrom(fd, r.data(), r.size(), 0, reinterpret_cast<sockaddr*>(&client), &n);
        have_client = size > 0;
        return r;
    }
    void send(const std::array<uint8_t, 100>& p) {
        test::require(have_client, "server knows the controller's address");
        ::sendto(fd, p.data(), p.size(), 0, reinterpret_cast<const sockaddr*>(&client), sizeof client);
    }
};

// read() drains what has arrived; loopback delivery is not instantaneous: poll briefly
template <class Pred>
VpadInput read_until(DsuController& dsu, Pred pred) {
    VpadInput v = dsu.read();
    for (int i = 0; i < 200 && !pred(v); ++i) {
        std::this_thread::sleep_for(1ms);
        v = dsu.read();
    }
    return v;
}

bool near(float a, float b) { return std::abs(a - b) < 1e-5f; }

}  // namespace

int main() {
    {   // no or bad endpoint: no socket, neutral input, no crash
        DsuController none;
        none.initialize(nullptr);
        DsuController empty;
        empty.initialize("");
        DsuController bad;
        bad.initialize("not-an-ip");
        DsuController zero_port;
        zero_port.initialize("127.0.0.1:0");
        test::require(none.read().buttons == 0 && empty.read().buttons == 0 && bad.read().buttons == 0 &&
                          zero_port.read().sticks == std::array<float, 4>{},
                      "an unset, empty or invalid NWIIU_DSU_SERVER leaves the input neutral");
    }

    Server server;
    DsuController dsu;
    const std::string endpoint = "127.0.0.1:" + std::to_string(server.port);
    dsu.initialize(endpoint.c_str());
    test::require(dsu.read().buttons == 0, "no packet yet: neutral");
    ssize_t size = 0;
    const auto req = server.request(size);
    test::require(size == 28 && std::memcmp(req.data(), "DSUC", 4) == 0 && req[4] == 0xE9 && req[5] == 0x03 &&
                      req[6] == 12 && get32(&req[16]) == 0x100002 && req[20] == 1 && req[21] == 0,
                  "subscription: DSUC v1001, pad data, by slot, slot 0");
    {
        auto copy = req;
        const uint32_t crc = get32(&copy[8]);
        put32(&copy[8], 0);
        test::require(crc32_of(copy.data(), 28) == crc, "subscription carries a valid CRC32");
    }

    // decode: buttons, sticks (dead zone 0.04), touch (854x480 -> raw), motion (DSU -> Cafe axes/units)
    Pad pad;
    pad.buttons1 = 0x01 | 0x08 | 0x10 | 0x80;  // minus, plus, up, left
    pad.buttons2 = 0x01 | 0x20 | 0x80;         // zl, a, y
    pad.home = 1;
    pad.sticks = {254, 127, 127, 0};
    pad.touch = true;
    pad.touch_x = 853;
    pad.touch_y = 0;
    pad.accel = {0.5f, -1.0f, 0.25f};
    pad.gyro = {36.0f, -72.0f, 180.0f};
    server.send(packet(pad, 10));
    auto v = read_until(dsu, [](const VpadInput& s) { return s.buttons != 0; });
    using namespace vpad_button;
    test::require(v.buttons == (minus | plus | up | left | zl | a | y | home),
                  "DSU button bits map to the Wii U labels (RWUG), home separate");
    test::require(near(v.sticks[0], 1.0f) && v.sticks[1] == 0.0f && v.sticks[2] == 0.0f && near(v.sticks[3], -1.0f),
                  "sticks: 127 = centre, 254 / 0 = full tilt +1 / -1");
    test::require(v.touch.down && v.touch.x == 4095 && v.touch.y == 4095,
                  "touch: right edge -> x 4095, top row -> y 4095 (VPAD raw orientation)");
    test::require(near(v.acceleration[0], -0.5f) && near(v.acceleration[1], -1.0f) &&
                      near(v.acceleration[2], -0.25f),
                  "acceleration: x and z negated, y kept (DSU -> Cafe orientation)");
    test::require(near(v.gyro[0], -0.1f) && near(v.gyro[1], 0.2f) && near(v.gyro[2], 0.5f),
                  "gyro: deg/s -> revolutions/s, pitch and yaw negated");

    // rejected packets keep the last good state
    Pad other;
    other.buttons2 = 0x40;  // b
    server.send(packet(other, 11, 1001, false));
    server.send(packet(other, 12, 1000));
    server.send(packet(other, 13, 1001, true, 1));
    server.send(packet(other, 9));   // older sequence
    server.send(packet(other, 10));  // same sequence
    std::this_thread::sleep_for(20ms);
    v = dsu.read();
    test::require(v.buttons == (minus | plus | up | left | zl | a | y | home),
                  "bad CRC, wrong version, another slot, an older or repeated sequence: ignored");

    // 1 kHz burst: the newest packet wins; a button and a stick changed in the same packet arrive together
    Pad step;
    for (uint32_t i = 0; i < 200; ++i) {
        step.sticks = {uint8_t(127 + (i % 100)), 127, 127, 127};
        step.buttons2 = i == 199 ? 0x20 : 0;  // a, only in the last packet
        step.touch = false;
        server.send(packet(step, 100 + i));
        std::this_thread::sleep_for(1ms);
    }
    v = read_until(dsu, [](const VpadInput& s) { return s.buttons == a; });
    test::require(v.buttons == a && near(v.sticks[0], (99.0f / 127.0f - 0.04f) / 0.96f),
                  "after a 1 kHz burst the newest packet's button and stick are read together");
    test::require(!v.touch.down, "touch released with the newest packet");

    Pad drift;
    drift.sticks = {129, 125, 127, 127};
    server.send(packet(drift, 300));
    v = read_until(dsu, [](const VpadInput& s) { return s.buttons == 0; });
    test::require(v.buttons == 0 && v.sticks == std::array<float, 4>{},
                  "a 2/127 drift (length 0.022) is inside the 0.04 radial dead zone: centred");

    // RWUG stops sending: after 500 ms the input returns to neutral
    std::this_thread::sleep_for(650ms);
    v = dsu.read();
    test::require(v.buttons == 0 && v.sticks == std::array<float, 4>{} && !v.touch.down &&
                      v.gyro == std::array<float, 3>{},
                  "no packet for more than 500 ms: neutral input");
    server.send(packet(pad, 400));
    v = read_until(dsu, [](const VpadInput& s) { return s.buttons != 0; });
    test::require(v.buttons == (minus | plus | up | left | zl | a | y | home), "packets after a timeout reconnect");
    std::puts("dsu_controller_test: ok");
    return 0;
}
