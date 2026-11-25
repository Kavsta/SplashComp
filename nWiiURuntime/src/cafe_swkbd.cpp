#include "runtime/cafe_swkbd.h"

#include "runtime/cafe_runtime.h"
#include "runtime/memory.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace nwii::runtime {
namespace {
constexpr uint32_t kStubBase = 0xC1000100;
// Handler base names (export name without "Swkbd" prefix and "__..." suffix).
constexpr const char* kNames[] = {
    "AppearKeyboard", "AppearInputForm", "Calc",
    "GetStateKeyboard", "GetStateInputForm",
    "IsDecideOkButton", "IsDecideCancelButton",
    "DisappearKeyboard", "GetKeyboardCondition", "Create"};
constexpr uint32_t kNameCount = sizeof(kNames) / sizeof(kNames[0]);
// KeyboardArg::ReceiverArg offsets (arg + 0xA8).
constexpr uint32_t kReceiverArg = 0xA8;
constexpr uint32_t kRecvBuffer = kReceiverArg + 0x4;
constexpr uint32_t kRecvSize = kReceiverArg + 0x8;
constexpr char kCycle[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 ";

bool writable(const GuestMemory& memory, uint32_t address, uint32_t size,
              uint32_t pc) {
    try {
        memory.validate_range(address, size, pc, MemoryAccess::write);
        return true;
    } catch (const GuestFault&) {
        return false;
    }
}
bool readable(const GuestMemory& memory, uint32_t address, uint32_t size,
              uint32_t pc) {
    try {
        memory.validate_range(address, size, pc, MemoryAccess::read);
        return true;
    } catch (const GuestFault&) {
        return false;
    }
}
} // namespace

CafeSwkbd::Config CafeSwkbd::Config::from_env() {
    Config config;
    const char* gate = std::getenv("NWIIU_SWKBD");
    config.enabled = gate != nullptr && gate[0] == '1';
    const char* text = std::getenv("NWIIU_SWKBD_TEXT");
    if (text != nullptr) config.initial_text = text;
    config.trace = std::getenv("NWIIU_SWKBD_TRACE") != nullptr;
    return config;
}

void CafeSwkbd::hint_once() {
    if (hint_printed_) return;
    hint_printed_ = true;
    std::fprintf(stderr,
                 "SWKBD hint: title opened the system keyboard; set "
                 "NWIIU_SWKBD=1\n");
}

void CafeSwkbd::write_buffer(GuestMemory& memory, uint32_t pc) {
    if (buffer_ == 0 || size_ <= 1) return;
    uint32_t cap = size_ - 1;
    if (limit_ > 0) cap = std::min(cap, limit_);
    const uint32_t units = static_cast<uint32_t>(
        std::min<size_t>(text_.size(), cap));
    // Never touch memory past `size_` units; skip silently when unmapped.
    if (!writable(memory, buffer_, (units + 1) * 2, pc)) return;
    for (uint32_t i = 0; i < units; ++i) {
        memory.write16(buffer_ + i * 2, static_cast<uint8_t>(text_[i]), pc);
    }
    memory.write16(buffer_ + units * 2, 0, pc);
}

uint32_t CafeSwkbd::appear_keyboard(GuestMemory& memory, uint32_t arg,
                                    uint32_t pc) {
    if (!config_.enabled) {
        hint_once();
        return 0;
    }
    state_ = 1;
    calls_in_state_ = 0;
    ok_ = cancel_ = false;
    buffer_ = size_ = limit_ = 0;
    if (arg != 0 && readable(memory, arg + kReceiverArg, 0x18, pc)) {
        buffer_ = memory.read32(arg + kRecvBuffer, pc);
        size_ = memory.read32(arg + kRecvSize, pc);
        limit_ = memory.read32(arg + kRecvSize + 4, pc);
        if (limit_ == 0xFFFFFFFFu) limit_ = 0;
    }
    text_ = config_.initial_text;
    if (config_.trace) {
        std::fprintf(stderr, "SWKBD appear buf=%08X size=%u limit=%u text=%s\n",
                     buffer_, size_, limit_, text_.c_str());
    }
    write_buffer(memory, pc);
    return 1;
}

uint32_t CafeSwkbd::appear_input_form() {
    hint_once();
    return 0;
}

uint32_t CafeSwkbd::calc(GuestMemory& memory, uint32_t info, uint32_t pc) {
    if (!config_.enabled || state_ == 0) return 0;
    uint32_t trigger = 0;
    if (info != 0 && readable(memory, info, 4, pc)) {
        const uint32_t vpad = memory.read32(info, pc);
        if (vpad != 0 && readable(memory, vpad, 8, pc)) {
            trigger = memory.read32(vpad + 4, pc);
        }
    }
    if (state_ == 1) {
        if (++calls_in_state_ >= kAppearCalcs) {
            state_ = 2;
            calls_in_state_ = 0;
        }
        return 0;
    }
    if (state_ != 2 || trigger == 0) return 0;
    uint32_t cap = size_ > 1 ? size_ - 1 : 0;
    if (limit_ > 0) cap = std::min(cap, limit_);
    bool changed = false;
    if (trigger & (kButtonA | kButtonPlus)) {
        if (!text_.empty()) {
            ok_ = true;
            if (config_.trace) {
                std::fprintf(stderr, "SWKBD ok text=%s\n", text_.c_str());
            }
        }
    } else if (trigger & kButtonB) {
        if (!text_.empty()) {
            text_.pop_back();
            changed = true;
        }
    } else if (trigger & (kButtonUp | kButtonDown)) {
        constexpr size_t n = sizeof(kCycle) - 1;
        if (text_.empty()) {
            if (cap > 0) text_.push_back(kCycle[0]);
        } else {
            size_t at = std::string_view(kCycle, n).find(text_.back());
            if (at == std::string_view::npos) at = 0;
            at = (trigger & kButtonUp) ? (at + 1) % n : (at + n - 1) % n;
            text_.back() = kCycle[at];
        }
        changed = true;
    } else if (trigger & kButtonRight) {
        if (text_.size() < cap) {
            text_.push_back('A');
            changed = true;
        }
    }
    if (changed) {
        write_buffer(memory, pc);
        if (config_.trace) {
            std::fprintf(stderr, "SWKBD text=%s\n", text_.c_str());
        }
    }
    return 0;
}

uint32_t CafeSwkbd::decide_ok(GuestMemory& memory, uint32_t out, uint32_t pc) {
    const uint32_t value = config_.enabled && ok_ ? 1 : 0;
    if (out != 0 && writable(memory, out, 1, pc)) memory.write8(out, value, pc);
    return value;
}

uint32_t CafeSwkbd::decide_cancel(GuestMemory& memory, uint32_t out,
                                  uint32_t pc) {
    const uint32_t value = config_.enabled && cancel_ ? 1 : 0;
    if (out != 0 && writable(memory, out, 1, pc)) memory.write8(out, value, pc);
    return value;
}

uint32_t CafeSwkbd::disappear_keyboard() {
    if (!config_.enabled) return 0;
    if (config_.trace && state_ != 0) std::fprintf(stderr, "SWKBD disappear\n");
    state_ = 0;
    calls_in_state_ = 0;
    ok_ = cancel_ = false;
    return 1;
}

uint32_t CafeSwkbd::keyboard_condition(GuestMemory& memory, uint32_t out,
                                       uint32_t pc) {
    if (out != 0 && writable(memory, out, 8, pc)) {
        memory.write32(out, 0, pc);
        memory.write32(out + 4, 0, pc);
    }
    return 0;
}

uint32_t CafeSwkbd::stub_count() { return kNameCount; }
const char* CafeSwkbd::stub_symbol(uint32_t index) { return kNames[index]; }
uint32_t CafeSwkbd::stub_address_at(uint32_t index) {
    return kStubBase + 4 * index;
}

uint32_t CafeSwkbd::stub_address(std::string_view mangled) {
    constexpr std::string_view prefix = "Swkbd";
    if (mangled.substr(0, prefix.size()) != prefix) return 0;
    mangled.remove_prefix(prefix.size());
    const size_t end = mangled.find("__");
    const std::string_view base = mangled.substr(0, end);
    for (uint32_t i = 0; i < kNameCount; ++i) {
        if (base == kNames[i]) return kStubBase + 4 * i;
    }
    return 0;
}

void CafeSwkbd::register_handlers(CafeRuntime& runtime,
                                  std::shared_ptr<CafeSwkbd> k) {
    auto reg = [&](const char* name, auto fn) {
        runtime.register_handler("swkbd", name, fn);
    };
    reg("AppearKeyboard", [k](CPUContext& cpu, GuestMemory& m) {
        cpu.gpr[3] = k->appear_keyboard(m, cpu.gpr[3], cpu.pc);
        return HleAction::return_to_lr;
    });
    reg("AppearInputForm", [k](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = k->appear_input_form();
        return HleAction::return_to_lr;
    });
    reg("Calc", [k](CPUContext& cpu, GuestMemory& m) {
        cpu.gpr[3] = k->calc(m, cpu.gpr[3], cpu.pc);
        return HleAction::return_to_lr;
    });
    reg("GetStateKeyboard", [k](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = k->state_keyboard();
        return HleAction::return_to_lr;
    });
    reg("GetStateInputForm", [](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = 0;
        return HleAction::return_to_lr;
    });
    reg("IsDecideOkButton", [k](CPUContext& cpu, GuestMemory& m) {
        cpu.gpr[3] = k->decide_ok(m, cpu.gpr[3], cpu.pc);
        return HleAction::return_to_lr;
    });
    reg("IsDecideCancelButton", [k](CPUContext& cpu, GuestMemory& m) {
        cpu.gpr[3] = k->decide_cancel(m, cpu.gpr[3], cpu.pc);
        return HleAction::return_to_lr;
    });
    reg("DisappearKeyboard", [k](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = k->disappear_keyboard();
        return HleAction::return_to_lr;
    });
    reg("GetKeyboardCondition", [k](CPUContext& cpu, GuestMemory& m) {
        cpu.gpr[3] = k->keyboard_condition(m, cpu.gpr[3], cpu.pc);
        return HleAction::return_to_lr;
    });
    reg("Create", [k](CPUContext& cpu, GuestMemory&) {
        cpu.gpr[3] = k->config_.enabled ? 1 : 0;
        return HleAction::return_to_lr;
    });
}
} // namespace nwii::runtime
