#pragma once

#include "runtime/vpad_input.h"

#include <chrono>

namespace nwii::runtime {

// Receives slot zero from the RWUG Client on a Wii U in DSU mode.
class DsuController {
public:
    DsuController() = default;
    ~DsuController();
    DsuController(const DsuController&) = delete;
    DsuController& operator=(const DsuController&) = delete;

    void initialize(const char* address);
    VpadInput read();

private:
    using Clock = std::chrono::steady_clock;

    int socket_{-1};
    uint32_t client_id_{};
    uint32_t sequence_{};
    Clock::time_point last_packet_{};
    Clock::time_point next_request_{};
    VpadInput state_{};
};

} // namespace nwii::runtime
