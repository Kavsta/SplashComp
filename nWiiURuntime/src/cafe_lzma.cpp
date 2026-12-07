#include "runtime/cafe_runtime.h"

#include <array>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

#include "Lzma2Dec.h"

namespace nwii::runtime {
namespace {

// Offsets in the SDK 9.20 PPC32 CLzmaDec. CLzma2Dec embeds it at offset 0.
constexpr uint32_t kDictionary = 20;
constexpr uint32_t kDictionaryPos = 36;
constexpr uint32_t kDictionarySize = 40;

// The game supplies its own output dictionary. Probability tables stay on
// the host for the dictionary interface, and are released by FreeProbs or
// when the runtime ends. Host pointers never enter guest memory.
struct Decoder {
    explicit Decoder(bool lzma2) : lzma2(lzma2) {}

    CLzma2Dec state{};
    const bool lzma2;
    bool initialized{};

    ~Decoder() { std::free(state.decoder.probs); }
};

struct Decoders {
    std::mutex mutex;
    std::map<uint32_t, std::unique_ptr<Decoder>> by_address;
};

ISzAlloc allocator{
    [](void*, size_t size) { return std::malloc(size); },
    [](void*, void* ptr) { std::free(ptr); },
};

SRes allocate(Decoder& decoder, bool lzma2, const CPUContext& cpu, GuestMemory& memory) {
    if (lzma2) {
        return Lzma2Dec_AllocateProbs(&decoder.state, static_cast<Byte>(cpu.gpr[4]), &allocator);
    }
    std::array<Byte, LZMA_PROPS_SIZE> props{};
    if (cpu.gpr[5] < props.size()) {
        return SZ_ERROR_UNSUPPORTED;
    }
    memory.read_bytes(cpu.gpr[4], props, cpu.pc);
    return LzmaDec_AllocateProbs(&decoder.state.decoder, props.data(), props.size(), &allocator);
}

SRes decode(Decoder& decoder, bool lzma2, const CPUContext& cpu, GuestMemory& memory) {
    const auto address = cpu.gpr[3];
    memory.validate_range(address, kDictionarySize + 4, cpu.pc, MemoryAccess::read);
    const auto limit = cpu.gpr[4];
    const auto input = cpu.gpr[5];
    const auto input_size = memory.read32(cpu.gpr[6], cpu.pc);
    const auto dictionary = memory.read32(address + kDictionary, cpu.pc);
    const auto capacity = memory.read32(address + kDictionarySize, cpu.pc);
    const auto position = memory.read32(address + kDictionaryPos, cpu.pc);
    if (!decoder.initialized || position > limit || limit > capacity ||
        cpu.gpr[7] > LZMA_FINISH_END || (capacity != 0 && dictionary == 0) ||
        (input_size != 0 && input == 0)) {
        return SZ_ERROR_PARAM;
    }
    memory.validate(address + kDictionaryPos, 4, cpu.pc, MemoryAccess::write);
    memory.validate(cpu.gpr[6], 4, cpu.pc, MemoryAccess::write);
    memory.validate(cpu.gpr[8], 4, cpu.pc, MemoryAccess::write);

    // The arena lets the SDK decode directly into guest memory. Keep the
    // same dictionary semantics on paged and callback-backed memory.
    Byte empty{};
    std::vector<Byte> input_copy;
    std::vector<Byte> output_copy;
    const Byte* src = &empty;
    Byte* output = &empty;
    if (input_size != 0) {
        src = memory.checked_span(input, input_size, cpu.pc, MemoryAccess::read);
        if (src == nullptr ||
            (uint64_t{input} < uint64_t{dictionary} + capacity &&
             uint64_t{dictionary} < uint64_t{input} + input_size)) {
            memory.validate_range(input, input_size, cpu.pc, MemoryAccess::read);
            input_copy.resize(input_size);
            memory.read_bytes(input, input_copy, cpu.pc);
            src = input_copy.data();
        }
    }
    if (capacity != 0) {
        output = memory.checked_span(dictionary, capacity, cpu.pc, MemoryAccess::write);
        if (output == nullptr) {
            memory.validate_range(dictionary, capacity, cpu.pc, MemoryAccess::write);
            output_copy.resize(capacity);
            memory.read_bytes(dictionary, output_copy, cpu.pc);
            output = output_copy.data();
        }
    }

    auto& state = decoder.state.decoder;
    state.dic = output;
    state.dicPos = position;
    state.dicBufSize = capacity;
    SizeT consumed = input_size;
    auto status = LZMA_STATUS_NOT_SPECIFIED;
    const auto mode = static_cast<ELzmaFinishMode>(cpu.gpr[7]);
    const auto result = lzma2
        ? Lzma2Dec_DecodeToDic(&decoder.state, limit, src, &consumed, mode, &status)
        : LzmaDec_DecodeToDic(&state, limit, src, &consumed, mode, &status);
    state.dic = nullptr;
    state.buf = nullptr;

    if (state.dicPos > position) {
        const auto produced = static_cast<uint32_t>(state.dicPos - position);
        if (output_copy.empty()) {
            memory.mark_written(dictionary + position, produced);
        } else {
            memory.write_bytes(dictionary + position,
                               std::span(output_copy).subspan(position, produced), cpu.pc);
        }
    }
    memory.write32(address + kDictionaryPos, static_cast<uint32_t>(state.dicPos), cpu.pc);
    memory.write32(cpu.gpr[6], static_cast<uint32_t>(consumed), cpu.pc);
    memory.write32(cpu.gpr[8], status, cpu.pc);
    return result;
}

} // namespace

void register_lzma920(CafeRuntime& runtime) {
    const auto states = std::make_shared<Decoders>();
    for (bool lzma2 : {false, true}) {
        const std::string name = lzma2 ? "Lzma2Dec_" : "LzmaDec_";
        runtime.register_handler("lzma920", name + "AllocateProbs",
            [states, lzma2](CPUContext& cpu, GuestMemory& memory) {
                std::lock_guard lock(states->mutex);
                const auto address = cpu.gpr[3];
                memory.validate_range(address, kDictionarySize + 4, cpu.pc, MemoryAccess::write);
                auto decoder = std::make_unique<Decoder>(lzma2);
                const auto result = allocate(*decoder, lzma2, cpu, memory);
                if (result == SZ_OK) {
                    states->by_address.insert_or_assign(address, std::move(decoder));
                }
                cpu.gpr[3] = result;
                return HleAction::return_to_lr;
            });
        runtime.register_handler("lzma920", name + "Init",
            [states, lzma2](CPUContext& cpu, GuestMemory& memory) {
                std::lock_guard lock(states->mutex);
                if (const auto it = states->by_address.find(cpu.gpr[3]);
                    it != states->by_address.end() && it->second->lzma2 == lzma2) {
                    auto& decoder = *it->second;
                    if (lzma2) {
                        Lzma2Dec_Init(&decoder.state);
                    } else {
                        LzmaDec_Init(&decoder.state.decoder);
                    }
                    memory.write32(cpu.gpr[3] + kDictionaryPos, 0, cpu.pc);
                    decoder.initialized = true;
                }
                return HleAction::return_to_lr;
            });
        runtime.register_handler("lzma920", name + "DecodeToDic",
            [states, lzma2](CPUContext& cpu, GuestMemory& memory) {
                std::lock_guard lock(states->mutex);
                const auto it = states->by_address.find(cpu.gpr[3]);
                cpu.gpr[3] = it == states->by_address.end() || it->second->lzma2 != lzma2
                    ? SZ_ERROR_PARAM : decode(*it->second, lzma2, cpu, memory);
                return HleAction::return_to_lr;
            });
        runtime.register_handler("lzma920", name + "FreeProbs",
            [states](CPUContext& cpu, GuestMemory&) {
                std::lock_guard lock(states->mutex);
                states->by_address.erase(cpu.gpr[3]);
                return HleAction::return_to_lr;
            });
    }
}

} // namespace nwii::runtime
