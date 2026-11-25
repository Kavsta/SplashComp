#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace nwii::runtime {
class CafeRuntime;
class GuestMemory;

// Generic nn::swkbd (Wii U system keyboard) keyboard-only HLE. Titles load
// swkbd.rpl through OSDynLoad; every export used to resolve to a return-0 stub,
// so a title waiting for the keyboard never progressed. With the gate on the
// keyboard "appears", a pre-typed text lands in the title's UTF-16BE buffer and
// the A/PLUS button confirms it. Default off (see Config).
class CafeSwkbd {
public:
    struct Config {
        bool enabled{};
        std::string initial_text; // ASCII, typed when the keyboard appears
        bool trace{};
        // NWIIU_SWKBD, NWIIU_SWKBD_TEXT, NWIIU_SWKBD_TRACE (read every call).
        static Config from_env();
    };

    // VPAD trigger bits used for scripted typing.
    static constexpr uint32_t kButtonA = 0x8000;
    static constexpr uint32_t kButtonB = 0x4000;
    static constexpr uint32_t kButtonPlus = 0x8;
    static constexpr uint32_t kButtonUp = 0x200;
    static constexpr uint32_t kButtonDown = 0x100;
    static constexpr uint32_t kButtonRight = 0x400;
    // Calc calls spent in the "appearing" state (fade-in) before "displayed".
    static constexpr uint32_t kAppearCalcs = 8;

    explicit CafeSwkbd(Config config) : config_(std::move(config)) {}

    // nn::swkbd::AppearKeyboard(const KeyboardArg&): returns 1 when shown.
    uint32_t appear_keyboard(GuestMemory& memory, uint32_t arg, uint32_t pc);
    // nn::swkbd::Calc(const ControllerInfo&): first word -> VPADStatus*.
    uint32_t calc(GuestMemory& memory, uint32_t info, uint32_t pc);
    uint32_t state_keyboard() const { return state_; }
    uint32_t decide_ok(GuestMemory& memory, uint32_t out, uint32_t pc);
    uint32_t decide_cancel(GuestMemory& memory, uint32_t out, uint32_t pc);
    uint32_t disappear_keyboard();
    uint32_t keyboard_condition(GuestMemory& memory, uint32_t out, uint32_t pc);
    // AppearInputForm: unimplemented, only the one-shot hint.
    uint32_t appear_input_form();

    const std::string& text() const { return text_; }
    bool hint_printed() const { return hint_printed_; }

    // Registers the "swkbd" import handlers (one shared instance).
    static void register_handlers(CafeRuntime& runtime,
                                  std::shared_ptr<CafeSwkbd> keyboard);
    // Export name table: a mangled export ("SwkbdCalc__3RplFRCQ3...") to its
    // stub address, 0 when the export has no dedicated handler.
    static uint32_t stub_address(std::string_view mangled_export);
    // Handler symbol and address of table entry `index` (< stub_count()).
    static uint32_t stub_count();
    static const char* stub_symbol(uint32_t index);
    static uint32_t stub_address_at(uint32_t index);

private:
    void hint_once();
    void write_buffer(GuestMemory& memory, uint32_t pc);

    Config config_;
    uint32_t state_{};
    uint32_t calls_in_state_{};
    bool ok_{};
    bool cancel_{};
    bool hint_printed_{};
    std::string text_;
    uint32_t buffer_{};
    uint32_t size_{};  // UTF-16 units available
    uint32_t limit_{}; // 0 = none
};
} // namespace nwii::runtime
