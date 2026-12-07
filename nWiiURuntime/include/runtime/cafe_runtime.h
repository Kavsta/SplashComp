#pragma once

#include "runtime/executor.h"
#include "runtime/cafe_proc_ui.h"
#include "runtime/cafe_padscore.h"
#include "runtime/cafe_act.h"
#include "runtime/gx2_runtime.h"
#include "runtime/vpad_input.h"

#include <array>
#include <atomic>
#include <mutex>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <utility>

namespace nwii::runtime {
class Machine;
struct AxCapture;
class CafeRuntime {
public:
    explicit CafeRuntime(ExecutionImage& image);
    void attach_machine(Machine& machine) {
        machine_ = &machine;
        gx2_.attach_machine(machine);
    }
    void register_handler(std::string module, std::string symbol,
                          HleHandler handler);
    void register_imports(Executor& executor) const;
    void service_audio_frame();
    void service_audio_clock(uint64_t monotonic_ns);
    void set_audio_profile(bool enabled) { audio_profile_.store(enabled, std::memory_order_relaxed); }
    bool audio_profile() const { return audio_profile_.load(std::memory_order_relaxed); }
    void set_audio_bulk(bool enabled) { audio_bulk_ = enabled; }
    void set_audio_aux_enabled(bool enabled) { audio_aux_enabled_ = enabled; }
    void reset_audio_host_clock() { audio_host_ns_ = audio_host_fraction_ = 0; }
    static constexpr size_t kAudioFrameSamples = 144 * 2;
    void capture_audio_frame(uint32_t data);
    void prepare_audio_frame(uint32_t data);
    bool pop_audio_frame(
        std::array<int16_t, kAudioFrameSamples>& samples);
    enum class AudioCallbackStage { none, begin, aux, final };
    uint64_t audio_generation() const { return audio_generation_; }
    bool audio_callback_current(AudioCallbackStage stage, uint32_t data,
                                uint32_t function, uint32_t user_data) const;
    void begin_audio_callback(AudioCallbackStage stage, uint32_t data);
    void end_audio_callback(AudioCallbackStage stage, uint32_t data);
    void set_vpad_input(VpadInput input);
    void set_vpad_buttons(uint32_t buttons);
    void set_vpad_sticks(float lx, float ly, float rx = 0, float ry = 0);
    void queue_vpad_touch(uint16_t x, uint16_t y, bool down, bool motion,
                          uint64_t arrival_us = 0);
    void cancel_vpad_touch();
    Gx2Runtime& gx2() { return gx2_; }
    const Gx2Runtime& gx2() const { return gx2_; }
    CafeProcUi& proc_ui() { return proc_ui_; }
    const CafeProcUi& proc_ui() const { return proc_ui_; }
    CafePadscore& padscore() { return padscore_; }
    const CafePadscore& padscore() const { return padscore_; }
    CafeAct& act() { return act_; }
    const CafeAct& act() const { return act_; }

private:
    struct AxVoice {
        bool acquired{};
        bool playing{};
        bool looping{};
        bool streaming{};
        bool protected_state{};
        uint16_t format{};
        uint16_t volume{0x8000};
        int16_t volume_delta{};
        uint32_t data{};
        // Current, loop and end addresses can refer to different stream blocks.
        // data remains the API's reference base for non-Ex offsets.
        uint32_t sample_data{};
        uint32_t loop_data{};
        uint32_t end_data{};
        uint32_t loop_offset{};
        uint32_t end_offset{};
        uint32_t current_offset{};
        uint32_t loop_count{};
        uint32_t ratio{0x10000};
        uint32_t fraction{};
        uint16_t pred_scale{};
        std::array<int16_t, 16> coefficients{};
        std::array<int16_t, 2> previous{};
        uint16_t loop_pred_scale{};
        std::array<int16_t, 2> loop_previous{};
        struct ChannelMix {
            std::array<uint16_t, 4> volume{};
            std::array<int16_t, 4> delta{};
        };
        // Device, device instance, channel, then main/Aux A/B/C.
        std::array<std::array<std::array<ChannelMix, 6>, 2>, 2> mix{};
    };
    AxVoice& ax_voice(uint32_t address);
    void trace_audio_voice(const char* operation, const CPUContext& cpu, const AxVoice& voice);
    int16_t decode_audio_sample(AxVoice& voice);
    bool advance_audio_voice(AxVoice& voice);
    void mix_audio_frame();
    void finish_audio_device(size_t device);
    void queue_audio_samples(uint32_t samples);
    ExecutionImage& image_;
    Machine* machine_{};
    std::array<uint32_t, 2> final_mix_callbacks_{};
    std::map<uint32_t, uint32_t> device_upsample_stages_;
    std::map<std::tuple<uint32_t, uint32_t, uint32_t>,
             std::pair<uint32_t, uint32_t>> aux_callbacks_;
    std::array<std::array<uint16_t, 3>, 3> aux_return_volume_{};
    std::array<std::array<bool, 3>, 3> aux_processed_{};
    uint64_t audio_generation_{};
    std::array<uint32_t, 64> app_frame_callbacks_{};
    uint32_t frame_callback_{};
    uint32_t drcvs_mode_{};
    int32_t audio_protect_depth_{};
    uint32_t audio_sample_phase_{};
    uint16_t audio_renderer_samples_{144};
    uint64_t audio_host_ns_{};
    uint64_t audio_host_fraction_{};
    bool audio_aux_enabled_{true};
    bool audio_bulk_{};
    std::atomic<bool> audio_profile_{};
    std::shared_ptr<AxCapture> audio_capture_;
    std::array<AxVoice, 96> ax_voices_{};
    std::array<std::array<int16_t, kAudioFrameSamples>, 64> audio_frames_{};
    size_t audio_read_{};
    size_t audio_write_{};
    size_t audio_count_{};
    std::mutex vpad_input_mutex_;
    VpadInput vpad_input_{};
    uint32_t vpad_last_buttons_{};
    struct VpadTouch {
        uint16_t x{}, y{};
        bool down{}, motion{};
        uint64_t arrival_us{};
    };
    // The host event thread produces, the guest VPADRead consumes: a fixed
    // ring under a mutex (no heap), and an atomic flag so an idle poll (the
    // normal case) takes no lock.
    static constexpr size_t kVpadTouchRing = 8;
    VpadTouch vpad_touch_{};  // consumer-owned
    VpadInput::Touch vpad_dsu_touch_{};
    std::mutex vpad_touch_mutex_;
    std::array<VpadTouch, kVpadTouchRing> vpad_touch_ring_{};
    size_t vpad_touch_head_{}, vpad_touch_count_{};
    bool vpad_touch_cancel_{};
    std::atomic<bool> vpad_touch_pending_{false};
    // Advance vpad_touch_ to the next queued event; true if one was taken.
    bool next_vpad_touch();
    CafeProcUi proc_ui_;
    CafePadscore padscore_;
    CafeAct act_;
    Gx2Runtime gx2_;
    std::map<std::string, std::map<std::string, HleHandler>> handlers_;
};
} // namespace nwii::runtime
