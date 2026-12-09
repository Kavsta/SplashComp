#pragma once
#include <array>
#include "runtime/gx2_aperture_fast.h"
#include "runtime/swap_pacer.h"
#include "runtime/display_list_arena.h"
#include "runtime/executor.h"
#include "runtime/gx2_sampler_value.h"
#include <cstddef>
#include <functional>
#include <memory>
#include <map>

#include <span>
#include <vector>
#include <utility>
#include <cstdint>

namespace nwii::runtime {
class CafeRuntime;
class ExecutionImage;
class GuestMemory;
class Machine;

enum class Gx2Opcode : uint16_t {
    load_context = 1,
};

template <std::size_t Count> struct Gx2ScalarState {
    bool valid{};
    std::array<uint32_t, Count> args{};

    bool operator==(const Gx2ScalarState&) const = default;
};

struct Gx2ScanBufferState {
    bool valid{};
    uint32_t address{};
    uint32_t size{};
    uint32_t mode{};
    uint32_t format{};
    uint32_t buffering{};
    uint32_t width{};
    uint32_t height{};
    uint32_t pitch{};

    bool operator==(const Gx2ScanBufferState&) const = default;
};

struct Gx2AttribBufferState {
    bool valid{};
    uint32_t address{};
    uint32_t size{};
    uint32_t stride{};

    bool operator==(const Gx2AttribBufferState&) const = default;
};
struct Gx2UniformBlockState {
    bool valid{};
    uint32_t address{};
    uint32_t size{};

    bool operator==(const Gx2UniformBlockState&) const = default;
};


struct Gx2DrawState {
    bool valid{};
    bool indexed{};
    uint32_t mode{};
    uint32_t count{};
    uint32_t index_type{};
    uint32_t indices{};
    uint32_t offset{};
    uint32_t instances{};

    bool operator==(const Gx2DrawState&) const = default;
};

struct Gx2DisplayListState {
    uint32_t address{};
    uint32_t capacity{};
    uint32_t size{};
    bool profiling{};

    bool operator==(const Gx2DisplayListState&) const = default;
};

struct Gx2DisplayListContext {
    bool active{};
    uint32_t address{};
    uint32_t capacity{};
    uint32_t size{};
    bool profiling{};
    std::array<Gx2DisplayListState, 4> stack{};
    uint32_t depth{};

    bool operator==(const Gx2DisplayListContext&) const = default;
};

struct Gx2InvalidateState {
    bool valid{};
    uint32_t count{};
    uint32_t mode{};
    uint32_t buffer{};
    uint32_t size{};
    uint32_t aligned_size{};

    bool operator==(const Gx2InvalidateState&) const = default;
};

struct Gx2InvalidateRecord {
    uint32_t mode{};
    uint32_t buffer{};
    uint32_t size{};
    bool operator==(const Gx2InvalidateRecord&) const = default;
};

struct Gx2State {
    bool initialized{};
    uint32_t main_core_id{0xFFFFFFFFu};
    uint32_t command_buffer_base{};
    uint32_t command_buffer_size{};
    uint32_t app_io_stack_base{};
    uint32_t app_io_stack_size{0x1000};
    uint32_t argc{};
    uint32_t argv{};
    uint32_t profile_mode{};
    uint32_t toss_stage{};
    bool events_initialized{};
    bool flip_callback_installed{};
    bool command_buffer_pool_initialized{};
    bool default_state_initialized{};
    uint32_t flush_count{};
    Gx2ScalarState<13> depth_stencil;
    Gx2ScalarState<6> stencil_mask;
    Gx2ScalarState<9> polygon_control;
    Gx2ScalarState<7> shader_mode;
    bool vertex_uniforms_valid{};
    bool pixel_uniforms_valid{};
    std::array<uint32_t, 1024> vertex_uniform_registers{};
    std::array<uint32_t, 1024> pixel_uniform_registers{};
    std::array<Gx2UniformBlockState, 16> vertex_uniform_blocks{};
    std::array<Gx2UniformBlockState, 16> pixel_uniform_blocks{};
    Gx2ScalarState<4> color_control;
    std::array<Gx2ScalarState<8>, 8> blend_controls;
    std::array<Gx2ScalarState<2>, 8> color_buffers;
    uint32_t depth_buffer_address{};
    uint32_t primitive_restart_index{0xFFFFFFFF};
    Gx2ScalarState<8> stream_out_enable;
    Gx2ScalarState<8> tessellation;
    Gx2ScalarState<2> tessellation_limits;
    Gx2ScalarState<8> depth_only_control;
    Gx2ScalarState<8> cull_only_control;
    Gx2ScalarState<8> polygon_offset;
    Gx2ScalarState<8> point_limits;
    Gx2ScalarState<8> stencil_mask_reg;
    Gx2ScalarState<8> stream_out_buffer;
    Gx2ScalarState<8> stream_out_context;
    Gx2ScalarState<8> stream_out_save;
    Gx2ScalarState<5> last_color_clear;
    uint64_t color_clear_count{};
    Gx2ScalarState<4> last_depth_stencil_clear;
    uint64_t depth_stencil_clear_count{};
    Gx2ScalarState<4> blend_constant;
    Gx2ScalarState<3> alpha_test;
    // GX2SetRasterizerClipControl[Ex] halfZClip (false = GL-style z in [-w,w])
    bool clip_half_z{};
    // Latte register mirrors used by the renderer pipeline blend state
    // (CB_BLEND0_CONTROL 0xA1E0, CB_COLOR_CONTROL 0xA202, CB_TARGET_MASK 0xA08E).
    uint32_t cb_blend0_control{0};
    // pmfix3 (NWIIU_MRT_BLEND): CB_BLENDn_CONTROL per colour target; bit n of
    // cb_blend_set = the game wrote target n (index 0 mirrors cb_blend0_control).
    std::array<uint32_t, 8> cb_blend_words{};
    uint8_t cb_blend_set{0};
    uint32_t cb_color_control{0x00CC0000};
    uint32_t cb_target_mask{0xF};
    Gx2ScalarState<8> target_channel_masks;
    Gx2ScalarState<2> alpha_to_mask;
    Gx2ScalarState<2> context_setup;
    Gx2ScalarState<6> viewport;
    Gx2ScalarState<4> scissor;
    uint32_t context_state_address{};
    Gx2ScanBufferState tv_scan_buffer;
    Gx2ScanBufferState drc_scan_buffer;
    bool tv_enabled{};
    bool drc_enabled{};
    Gx2ScalarState<2> last_scan_copy;
    uint64_t scan_copy_count{};
    Gx2ScalarState<2> tv_scale;
    Gx2ScalarState<2> drc_scale;
    Gx2ScalarState<2> default_allocator;
    Gx2ScalarState<2> special_state;
    uint32_t swap_interval{1};
    uint64_t vsync_wait_count{};
    uint32_t swap_count{};
    uint32_t flip_count{};
    uint64_t last_flip{};
    uint64_t last_vsync{};
    std::array<Gx2DisplayListContext, 3> display_lists{};
    uint32_t vertex_shader_address{};
    uint32_t pixel_shader_address{};
    uint32_t fetch_shader_address{};
    uint32_t compute_shader_address{};
    Gx2ScalarState<2> drc_gamma;
    // tphd-gx2: GX2SetTVGamma (float bits), GX2SetAAMode, GX2Set/GetMiscParam
    // (hang state / response / reset-swap timeout / swaps out of sync),
    // GX2RSetAllocator (alloc, free function pointers).
    Gx2ScalarState<2> tv_gamma;
    uint32_t aa_mode{};
    std::array<uint32_t, 4> misc_params{};
    Gx2ScalarState<2> gx2r_allocator;
    std::array<uint32_t, 32> vertex_texture_addresses{};
    std::array<uint32_t, 32> pixel_texture_addresses{};
    std::array<Gx2AttribBufferState, 16> attribute_buffers{};
    uint64_t draw_count{};
    Gx2DrawState last_draw;
    std::array<uint32_t, 18> pixel_sampler_addresses{};
    Gx2InvalidateState last_invalidate;
    // Ring of the most recent GX2Invalidate calls (mode != 0), `invalidate_seq`
    // counts all of them; draw-prep memo/cache consume it (pmr2b).
    uint64_t invalidate_seq{};
    std::array<Gx2InvalidateRecord, 128> invalidate_ring{};

    bool operator==(const Gx2State&) const = default;
};

enum class Gx2Event {
    clear_color,
    draw,
    copy_scan_buffer,
    swap_scan_buffers,
    clear_depth_stencil,  // pmrender: depth/stencil clear recorded in last_depth_stencil_clear
};

using Gx2EventCallback = void (*)(void*, Gx2Event, const Gx2State&);

// Surface operations the renderer may take over (pmsurf). The runtime asks
// the hook on the render-owning thread before doing the guest-memory work;
// a true return means "handled on the GPU, skip the guest-memory path".
struct Gx2SurfaceOp {
    enum class Kind : uint8_t { invalidate, copy, clear, copy_depth };
    Kind kind{};
    uint32_t a{};     // invalidate: buffer; copy: source descriptor; clear: descriptor
    uint32_t b{};     // invalidate: size;   copy: destination descriptor (copy_depth: depth buffer -> texture surface)
    uint32_t mode{};  // invalidate: GX2InvalidateMode bits
    uint32_t sub_resource_args{};  // copy: r4|r5|r7|r8 (mip/slice args)
    // csrender stage 2b: what the guest-RAM fallback needs when it runs on
    // the render thread (clear colour words, the GX2 call's pc for faults).
    std::array<uint32_t, 4> color{};
    uint32_t pc{};
};
using Gx2SurfaceHook = std::function<bool(const Gx2SurfaceOp&)>;

// csrender stage 2b: a GX2 descriptor (GX2Surface / colour / depth buffer)
// copied by value when a surface request is queued, so a request executed
// later does not read a guest stack temporary that has changed since.
struct Gx2DescriptorCopy {
    static constexpr uint32_t kMaxBytes = 0xB0;  // >= depth buffer (0xAC)
    uint32_t address{};
    uint32_t size{};  // 0 = none
    std::array<uint8_t, kMaxBytes> bytes{};
    bool covers(uint32_t at, uint32_t count) const {
        return size != 0 && at >= address &&
               uint64_t{at} + count <= uint64_t{address} + size;
    }
    uint32_t be32(uint32_t at) const {  // caller checked covers(at, 4)
        const uint8_t* p = bytes.data() + (at - address);
        return uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 |
               uint32_t{p[2]} << 8 | p[3];
    }
};
// Descriptor sizes a request reads (a, b) per kind; 0 = no descriptor.
inline std::array<uint32_t, 2> gx2_surface_op_descriptor_sizes(const Gx2SurfaceOp& op) {
    switch (op.kind) {
    case Gx2SurfaceOp::Kind::copy: return {0x74, 0x74};        // GX2Surface x2
    case Gx2SurfaceOp::Kind::copy_depth: return {0xAC, 0x74};  // depth buffer -> surface
    case Gx2SurfaceOp::Kind::clear: return {0x9C, 0};          // colour buffer
    case Gx2SurfaceOp::Kind::invalidate: return {0, 0};
    }
    return {0, 0};
}

class Gx2Runtime {
public:
    explicit Gx2Runtime(ExecutionImage& image);
    Gx2Runtime(const Gx2Runtime&) = delete;
    Gx2Runtime& operator=(const Gx2Runtime&) = delete;
    Gx2Runtime(Gx2Runtime&&) = delete;
    Gx2Runtime& operator=(Gx2Runtime&&) = delete;

    void register_handlers(CafeRuntime& runtime);
    void attach_machine(Machine& machine) { machine_ = &machine; }
    // Wall-clock vblank pacing (NWIIU_SWAP_PACE=1 builds a real-clock pacer
    // lazily; tests inject one with a fake clock). nullptr = unpaced.
    void set_swap_pacer(std::unique_ptr<SwapPacer> pacer,
                        std::unique_ptr<GuestClockTie> tie = nullptr) {
        pacer_ = std::move(pacer);
        clock_tie_ = std::move(tie);
        pacer_resolved_ = true;
        attach_clock_tie();
    }
    SwapPacer* swap_pacer() { return pacer_.get(); }
    void attach_event_callback(void* context, Gx2EventCallback callback) {
        event_context_ = context;
        event_callback_ = callback;
    }
    // Host-thread mode: renderer events must run on the host main thread
    // (SDL/window). When set, notify() hands each event to this dispatcher,
    // which runs it there synchronously.
    void set_event_dispatch(
        std::function<void(const std::function<void()>&)> dispatch) {
        event_dispatch_ = std::move(dispatch);
    }
    // (NWIIU_ASYNC_RENDER=1): the renderer records events into its
    // own command ring on the calling guest thread instead of running them
    // through event_dispatch_. The machine's main-thread wait loops call
    // main_service() (render thread = SDL main thread consumes the ring) and
    // main_wake() whenever a main-thread wait predicate may have changed.
    void set_async_render(std::function<void(int)> service,
                          std::function<void()> wake) {
        main_service_ = std::move(service);
        main_wake_ = std::move(wake);
        async_render_ = static_cast<bool>(main_service_);
    }
    bool async_render() const { return async_render_; }
    // csrender NWIIU_RENDER_THREAD (live-read render thread, render_thread.h):
    // the renderer reads guest memory when it executes a queued event, so the
    // runtime fences the guest writes that could overtake queued events.
    // ticket() = commands submitted so far; wait(ticket, kind) blocks the
    // guest thread until that many are executed; request(op) runs a surface
    // hook on the render thread behind all queued events and returns its
    // result; completed() = commands executed so far (default: ticket(), i.e.
    // a renderer that is never behind). Only valid with set_async_render.
    void set_render_live(std::function<uint64_t()> ticket,
                         std::function<void(uint64_t, int)> wait,
                         Gx2SurfaceHook request,
                         std::function<uint64_t()> completed = {}) {
        // Leaving live mode: nothing is in flight any more.
        flush_replay_quarantine_all();
        live_completed_ = completed ? std::move(completed) : ticket;
        live_ticket_ = std::move(ticket);
        live_wait_ = std::move(wait);
        live_surface_ = std::move(request);
        render_live_ = static_cast<bool>(live_ticket_) &&
                       static_cast<bool>(live_wait_);
    }
    bool render_live() const { return render_live_; }
    // csrender stage 2b: the guest-RAM path of a surface request that was
    // queued without a wait and that the renderer did not handle (a
    // misprediction). Reads the descriptors from `descriptors` (by-value
    // copies taken at request time), everything else from guest memory.
    // Runs on the render thread; uses no guest-thread state (the lazy scan
    // path is off in async-render mode). Returns false for kinds without a
    // fallback (invalidate).
    bool apply_surface_fallback(const Gx2SurfaceOp& op,
                                const std::array<Gx2DescriptorCopy, 2>& descriptors);
    // csrender stage 3 (NWIIU_RENDER_THREAD_FRAMES, default 0): how many
    // frames of draws may still be queued when the frame fence (GX2DrawDone,
    // or GX2SwapScanBuffers in a frame without one) returns. 0 = drain (the
    // console's DrawDone). 1 = wait only for the frame before this one, so
    // the render thread overlaps the guest's next frame; only correct for a
    // title that does not rewrite draw inputs before they are executed
    // (NWIIU_RENDER_THREAD_VERIFY counts those).
    void set_render_live_frames(uint32_t frames) { live_frames_ = frames > 1 ? 1 : frames; }
    // Not installed in async-render mode (the guest thread must not touch
    // the GPU there); surface ops then always take the guest-memory path.
    void set_surface_hook(Gx2SurfaceHook hook) {
        surface_hook_ = std::move(hook);
    }
    void main_service(int timeout_us) const {
        if (main_service_) {
            main_service_(timeout_us);
        }
    }
    void main_wake() const {
        if (main_wake_) {
            main_wake_();
        }
    }
    uint32_t register_display_list_handler(std::string name,
                                           HleHandler handler);
    bool record_display_list_command(uint32_t command,
                                     const CPUContext& cpu);
    bool copy_scan_buffer(uint32_t target, std::span<uint8_t> output) const;
    const Gx2State& state() const { return state_; }
    // pmgmem NWIIU_SCAN_GUEST_LAZY=1: deferred guest scan-buffer writes are
    // applied before any host write/read that could observe them.
    void flush_lazy_scan_all();
    void flush_lazy_scan_overlapping(uint32_t address, uint32_t size);
    uint64_t lazy_scan_deferred() const { return lazy_scan_deferred_; }
    uint64_t scan_copy_fast_count() const { return scan_copy_fast_count_; }
    uint64_t lazy_scan_flushes() const { return lazy_scan_flushes_; }
    std::vector<std::pair<uint32_t, uint32_t>> take_texture_invalidates() {
        return std::exchange(pending_texture_invalidates_, {});
    }
    // A TEXTURE-mode GX2Invalidate with size 0 carries no usable range (the
    // pointer is a texture descriptor, not the image): consumers re-validate
    // every cached guest texture once.
    bool take_texture_recheck() {
        return std::exchange(pending_texture_recheck_, false);
    }

private:
    enum class PreparedCommand : uint8_t {
        generic, vertex_shader, pixel_shader, fetch_shader,
        vertex_uniforms, pixel_uniforms, vertex_block, pixel_block,
        vertex_texture, pixel_texture, attrib_buffer,
    };
    struct RecordedDisplayListCommand {
        uint32_t command{};
        std::array<uint32_t, 8> gpr{};
        std::array<uint64_t, 8> fpr{};
        std::array<uint32_t, 5> stack{};
        std::vector<uint8_t> data;
    };
    struct RecordedDisplayList {
        uint32_t size{};
        uint32_t capacity{};
        uint32_t replay_address{};
        uint32_t replay_capacity{};
        std::vector<RecordedDisplayListCommand> commands;
        uint64_t last_used{};  // swap count of the last record/replay
        uint32_t payload_size{};  // computed once at End, reserved at replay
        uint32_t indexless_payload_size{};
        uint32_t max_index_size{};
        uint64_t recorded_swap{};  // pm-prepdraw stage 0: swap of GX2EndDisplayList
        // csrender: commands submitted before this list was re-recorded over
        // its replay block; the first replay waits for them (0 = none).
        uint64_t live_barrier{};
    };
    Gx2DisplayListContext& current_display_list();
    friend struct Gx2RuntimeTestAccess;
    bool replay_block_is_bound(uint32_t address, uint32_t capacity) const;
    void release_replay_block(uint32_t address, uint32_t capacity);
    void release_unbound_replay_blocks();
    void retire_stale_display_lists();
    // pmroute: give back the arena blocks of lists idle for > 2 swaps.
    size_t release_display_list_blocks_under_pressure(uint32_t skip_list);
    void copy_color_buffer_to_scan(uint32_t descriptor,
                                   const Gx2ScanBufferState& scan,
                                   uint32_t pc, int scan_target = -1);
    void apply_scan_copy(uint32_t image, uint32_t image_size,
                         const Gx2ScanBufferState& scan, bool bgra,
                         const std::vector<uint32_t>& table, uint32_t pc);
    void flush_lazy_scan_target(int index);
    static int scan_guest_lazy_level();
    void reserve_display_list_replay(uint32_t address, uint32_t pc,
                                     bool transient_indices = false);
    void report_replay_arena(bool failure, uint32_t failed_list = 0);
    void replay_display_list(uint32_t address, uint32_t size, uint32_t pc);
    void apply_prepared_command(PreparedCommand kind,
                                const RecordedDisplayListCommand& recorded,
                                uint32_t data_address, uint32_t pc);
    void refresh_prepared_replay();
    void notify(Gx2Event event) const {
        if (event_callback_ != nullptr) {
            if (event_dispatch_ && !async_render_) {
                event_dispatch_([this, event] {
                    event_callback_(event_context_, event, state_);
                });
                return;
            }
            event_callback_(event_context_, event, state_);
        }
    }
    bool surface_op(const Gx2SurfaceOp& op) const {
        if (render_live_) {
            return live_surface_ ? live_surface_(op) : false;
        }
        if (!surface_hook_ || async_render_) {
            return false;
        }
        bool handled = false;
        if (event_dispatch_) {
            event_dispatch_([&] { handled = surface_hook_(op); });
        } else {
            handled = surface_hook_(op);
        }
        return handled;
    }
    Gx2SurfaceHook surface_hook_;
    std::function<void(const std::function<void()>&)> event_dispatch_;
    bool async_render_{};
    bool render_live_{};
    std::function<uint64_t()> live_ticket_;
    std::function<void(uint64_t, int)> live_wait_;
    Gx2SurfaceHook live_surface_;
    std::function<uint64_t()> live_completed_;
    // csrender F5: released replay blocks not yet safe to reuse (ticket order).
    struct QuarantinedBlock { uint64_t ticket; uint32_t capacity, address; };
    std::vector<QuarantinedBlock> replay_quarantine_;
    void free_replay_block(uint32_t capacity, uint32_t address);
    void flush_replay_quarantine(bool wait);
    void flush_replay_quarantine_all() {
        for (const auto& block : replay_quarantine_)
            arena_add_free(block.capacity, block.address);
        replay_quarantine_.clear();
    }
    // hitch2 NWIIU_DL_ARENA_FAST: replay-arena free blocks (see
    // display_list_arena.h). Off = the multimap below, unchanged.
    static bool dl_arena_fast();
    void arena_add_free(uint32_t capacity, uint32_t address) {
        if (dl_arena_fast()) fast_free_.add(address, capacity);
        else replay_free_blocks_.emplace(capacity, address);
    }
    size_t arena_free_count() const {
        return dl_arena_fast() ? fast_free_.size() : replay_free_blocks_.size();
    }
    template <typename Fn>
    void arena_for_each_free(Fn fn) const {
        if (dl_arena_fast()) fast_free_.for_each(fn);
        else for (const auto& [bytes, address] : replay_free_blocks_) fn(bytes, address);
    }
    uint32_t live_frames_{};
    uint64_t live_frame_ticket_{};   // commands submitted at the last frame fence
    bool live_frame_fenced_{};       // a frame fence ran since the last swap
    // Frame fence: GX2DrawDone, and GX2SwapScanBuffers when the frame had no
    // DrawDone. frames 0: everything queued. frames 1: the previous frame.
    void live_frame_fence(int kind, bool is_swap) {
        if (!render_live_) return;
        const uint64_t now = live_ticket_();
        if (live_frames_ == 0) {
            live_wait_(now, kind);
        } else if (!is_swap || !live_frame_fenced_) {
            live_wait_(live_frame_ticket_, kind);
            live_frame_ticket_ = now;
        }
        live_frame_fenced_ = !is_swap;
    }
    std::function<void(int)> main_service_;
    std::function<void()> main_wake_;
    Machine* machine_{};
    SwapPacer* resolve_pacer();
    void pace_stats(uint64_t flips);
    std::unique_ptr<SwapPacer> pacer_;
    bool pacer_resolved_{};
    int64_t pace_stat_wall_{};
    uint64_t pace_stat_flips_{};
    uint64_t pace_stat_vsyncs_{};
    uint64_t pace_stat_reads_{};
    int64_t pace_sleep_ns_{};
    uint64_t pace_swap_blocks_{};  // swaps that blocked the guest thread
    int64_t pace_stat_sleep_{};
    int64_t pace_stat_idle_{};
    std::unique_ptr<GuestClockTie> clock_tie_;
    void attach_clock_tie();
    int64_t pace_last_flip_wall_{};
    std::array<uint64_t, 5> pace_hist_{};
    uint64_t pace_stat_ticks_{};
    void* event_context_{};
    Gx2EventCallback event_callback_{};
    GuestMemory& memory_;
    Gx2State state_;
    std::vector<uint8_t> surface_scratch_;
    std::vector<uint8_t> scan_scratch_;
    uint64_t scan_copy_fast_count_{};  // heapscan: in-place scan copies (tests)
    using ScanKey = std::array<uint32_t, 10>;
    std::array<std::pair<ScanKey, std::shared_ptr<const std::vector<uint32_t>>>, 2>
        scan_tables_{};
    int scan_tables_next_{0};
    struct LazyScan {
        bool active{};
        uint32_t image{};
        uint32_t image_size{};
        bool bgra{};
        Gx2ScanBufferState scan;
        std::shared_ptr<const std::vector<uint32_t>> table;
        uint32_t pc{};
    };
    std::array<LazyScan, 2> lazy_scan_{};
    std::array<bool, 2> lazy_scan_sticky_{};
    uint64_t lazy_scan_deferred_{};
    uint64_t lazy_scan_flushes_{};
    std::vector<HleHandler> display_list_handlers_;
    std::vector<PreparedCommand> display_list_prepared_commands_;
    bool prepared_replay_{};
    bool prepared_replay_trace_{};
    bool prepared_replay_diagnostics_{};
    bool registering_builtin_handlers_{};
    // NWIIU_EABI_STACK_ARGS (gx2_runtime.cpp parse_stack_arg_offset): byte
    // offset from r1 of the 9th integer argument (8 Cafe EABI, the default;
    // 40 legacy with NWIIU_EABI_STACK_ARGS=0).
    uint32_t stack_arg_offset_{8};
    // tphd-gx2 GX2AllocateTilingApertureEx / GX2FreeTilingAperture (Cemu
    // GX2_TilingAperture.cpp): a linear copy of one surface level in a private
    // guest window, written back on free when the CPU changed it.
    struct TilingAperture {
        bool used{};
        uint32_t address{};   // linear copy (guest)
        uint32_t size{};
        uint32_t image{};     // tiled level (guest)
        uint32_t image_size{};
        uint32_t pitch{}, width{}, height{}, mode{}, swizzle{}, bytes_per_element{};
        std::vector<uint8_t> handed_out;  // linear bytes as allocated
    };
    std::array<TilingAperture, 32> apertures_{};
    // tphd-perf NWIIU_APERTURE_FAST=1: plan + last-result de-tile
    // (gx2_aperture_fast.h); off = the per-pixel aperture_copy.
    aperture::Detiler aperture_detiler_;
    uint64_t aperture_stats_logged_{};
    std::string prepared_replay_control_;
    uint64_t prepared_replay_swap_{~uint64_t{0}};
    uint64_t prepared_replay_commands_{}, generic_replay_commands_{};
    std::vector<std::string> display_list_handler_names_;
    // gx2lean: which argument register carries the recorded payload address
    // (precomputed from the name; replaces per-command string compares).
    enum class PayloadArg : uint8_t { r3, indices_r6, uniforms_r5, surface_pair_r3_r6 };
    std::vector<PayloadArg> display_list_payload_arg_;
    // gx2lean replay: one scratch context per nesting depth (replays nest
    // through GX2CallDisplayList), reset per command instead of rebuilt.
    std::vector<std::unique_ptr<CPUContext>> replay_scratch_;
    // gx2lean record: capacity of the last finished recording per core, so
    // the next recording starts with room instead of growing from zero.
    std::array<size_t, 3> recording_capacity_hint_{};
    // gx2lean copydl: handler index by name for the PM4 shader-list path
    // (0 = not registered, else index + 1), filled on first use.
    std::map<std::string, uint32_t, std::less<>> display_list_index_by_name_;
    uint32_t display_list_index(std::string_view name);
    std::vector<uint8_t> display_list_stack_words_;
    std::vector<uint32_t> display_list_payload_bytes_;
    std::array<std::vector<RecordedDisplayListCommand>, 3>
        recording_display_lists_;
    std::array<std::array<std::vector<RecordedDisplayListCommand>, 4>, 3>
        recording_display_list_stack_;
    std::map<uint32_t, RecordedDisplayList> recorded_display_lists_;
    uint64_t last_display_list_gc_swap_{};
    uint64_t last_arena_class_report_swap_{};
    uint32_t arena_class_reports_{};
    std::vector<std::pair<uint32_t, uint32_t>> pending_texture_invalidates_;
    bool pending_texture_recheck_{};
    // Re-recorded lists may abandon a block while its descriptors remain bound.
    std::vector<std::pair<uint32_t, uint32_t>> retained_replay_blocks_;
    std::vector<uint32_t> active_replay_lists_;
    // zgfx3 NWIIU_SAMPLER_VALUE: call-time sampler word copies (gx2_sampler_value.h)
    SamplerValueState sampler_value_{};
    bool sampler_value_mapped_{};
    void sampler_value_census(uint32_t pc);
    uint32_t replay_data_cursor_{0x1000};
    bool transient_indices_{};
    uint32_t index_scratch_cursor_{};
    uint64_t stat_last_draws_{0};
    uint64_t stat_display_list_calls_{0};
    // pm-prepdraw stage 0 (NWIIU_DRAW_STATS): lists recorded / replayed since the
    // last DRAW-STATS line, and replays of a list recorded in an earlier swap.
    uint64_t stat_lists_recorded_{0};
    uint64_t stat_lists_replayed_{0};
    uint64_t stat_replays_older_{0};
    // Replay blocks released by re-recorded display lists: (address, size).
    // capacity -> address, allowing a best-fit lookup without a full scan.
    std::multimap<uint32_t, uint32_t> replay_free_blocks_;
    dlarena::FreeArena fast_free_;
};
} // namespace nwii::runtime
