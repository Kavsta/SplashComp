#include "runtime/gx2_texture_signature.h"
#include "runtime/memory.h"
#include "test_support.h"

#include <cstdint>
#include <vector>

namespace {
using namespace nwii::runtime;

std::vector<uint8_t> image(size_t size) {
    std::vector<uint8_t> bytes(size);
    for (size_t i = 0; i < size; ++i) {
        bytes[i] = static_cast<uint8_t>(i * 31 + 7);
    }
    return bytes;
}

void test_same_bytes_same_signature() {
    const auto a = image(0xE1000);
    const auto b = image(0xE1000);
    test::require(texture_signature(a) == texture_signature(b),
                  "identical bytes give identical signatures");
}

void test_change_in_first_middle_last_word_is_detected() {
    // Large enough that the stride is > 1; a word that is sampled must change
    // the signature. Words at index 0 and the last are always sampled; the
    // middle one is at a multiple of the stride.
    const size_t size = 0xE1000;
    const auto base = image(size);
    const size_t words = size / 8;
    const size_t stride = words / kTextureSignatureMaxSamples;
    test::require(stride > 1, "test image exercises a strided hash");
    const uint64_t reference = texture_signature(base);
    for (const size_t word : {size_t{0}, stride * 100, words - 1}) {
        auto changed = base;
        changed[word * 8 + 3] ^= 0xFF;
        test::require(texture_signature(changed) != reference,
                      "change in a sampled word changes the signature");
    }
}

void test_small_and_empty_images() {
    test::require(texture_signature({}) == texture_signature({}),
                  "empty image is stable");
    auto one = image(3);
    const uint64_t before = texture_signature(one);
    one[2] ^= 1;
    test::require(texture_signature(one) != before,
                  "sub-word image hashes every byte");
    auto odd = image(8 * 5 + 3);
    const uint64_t odd_before = texture_signature(odd);
    odd.back() ^= 1;
    test::require(texture_signature(odd) != odd_before,
                  "trailing bytes after the last word are hashed");
    test::require(texture_signature(image(16)) != texture_signature(image(24)),
                  "size participates in the signature");
}

void test_once_per_swap_gate() {
    TextureSignatureState state;
    int computes = 0;
    uint64_t value = 10;
    const auto compute = [&] { ++computes; return value; };

    test::require(validate_texture_signature(state, 5, compute) ==
                      TextureValidation::first && computes == 1,
                  "first check records the signature");
    test::require(validate_texture_signature(state, 5, compute) ==
                      TextureValidation::skip && computes == 1,
                  "same swap skips without hashing");
    value = 11;
    test::require(validate_texture_signature(state, 5, compute) ==
                      TextureValidation::skip && computes == 1,
                  "content change within the same swap is not noticed");
    test::require(validate_texture_signature(state, 6, compute) ==
                      TextureValidation::changed && computes == 2,
                  "next swap detects the change");
    test::require(validate_texture_signature(state, 7, compute) ==
                      TextureValidation::unchanged && computes == 3,
                  "next swap with same content is unchanged");
    value = 12;
    texture_signature_invalidate(state);
    test::require(validate_texture_signature(state, 7, compute) ==
                      TextureValidation::changed && computes == 4,
                  "invalidate bypasses the once-per-swap gate");
}
}  // namespace

// pmspeed3: sampled signature straight from paged guest memory (no copy) is
// the same value as the signature of a copy; visit_bytes covers the range in
// order, unmapped pages read as zeros.
void test_guest_memory_zero_copy_signature() {
    GuestMemory mem;
    const uint32_t base = 0x10000000;
    const uint32_t size = 0x31235;  // odd tail, several pages
    auto bytes = image(size);
    mem.map(base, 0x40000, {true, true, false});
    mem.write_bytes(base + 3, bytes, 0);  // unaligned start
    const uint32_t at = base + 3;
    std::vector<uint8_t> copy(size);
    mem.read_bytes(at, copy, 0);
    const uint64_t want = texture_signature(copy);
    const uint64_t got = texture_signature_sampled(
        size, [&](size_t off) { return mem.raw_load64(at + uint32_t(off)); },
        [&](size_t off) -> uint64_t { return mem.read8(at + uint32_t(off), 0); });
    test::require(want == got, "paged in-place signature == copy signature");
    std::vector<uint8_t> seen;
    const bool ok = mem.visit_bytes(at, size, 0, [&](const uint8_t* p, size_t n) {
        seen.insert(seen.end(), p, p + n);
    });
    test::require(ok && seen == copy, "visit_bytes yields the bytes in order");
    // changing a sampled word changes the signature
    mem.write8(at, uint8_t(bytes[0] ^ 1), 0);
    const uint64_t got2 = texture_signature_sampled(
        size, [&](size_t off) { return mem.raw_load64(at + uint32_t(off)); },
        [&](size_t off) -> uint64_t { return mem.read8(at + uint32_t(off), 0); });
    test::require(got2 != got, "in-place signature sees a changed first word");
}

// pmspeed3: chunked (page-split) signature == signature of the contiguous bytes,
// for every start offset class and sizes around page boundaries.
void test_chunked_signature_matches_contiguous() {
    const auto big = image(0x9000);
    for (size_t lead : {0u, 1u, 7u, 8u, 0xFF8u, 0xFFCu, 0xFFFu}) {
        for (size_t size : {size_t{3}, size_t{8}, size_t{100}, size_t{0x1000} - lead,
                            size_t{0x1000} - lead + 5, size_t{0x2345}, size_t{0x5001}}) {
            // build page-split chunks over a backing store laid out per page
            std::vector<uint8_t> store(((lead + size + 0xFFF) / 0x1000) * 0x1000);
            for (size_t k = 0; k < size; ++k) store[lead + k] = big[k];
            std::vector<const uint8_t*> chunks;
            for (size_t abs = lead; abs < lead + size;
                 abs = (abs & ~size_t{0xFFF}) + 0x1000) {
                chunks.push_back(store.data() + abs);
            }
            const std::span<const uint8_t> contiguous(big.data(), size);
            test::require(texture_signature_chunks(size, lead, chunks) ==
                              texture_signature(contiguous),
                          "chunked signature == contiguous signature");
            if (chunks.size() == 1) {
                const std::vector<const uint8_t*> one{big.data()};
                test::require(texture_signature_chunks(size, lead, one) ==
                                  texture_signature(contiguous),
                              "single chunk signature");
            }
        }
    }
}

void test_sample_cache_preserves_signature() {
    TextureSampleSignature cache;
    for (const size_t size : {size_t{0}, size_t{3}, size_t{8}, size_t{43},
                             size_t{32767}, size_t{65527}, size_t{1048583}}) {
        auto bytes = image(size);
        const auto check = [&] {
            test::require(cache.signature(bytes) == texture_signature(bytes),
                          "sample cache matches reference after mutation or reuse");
        };
        check(); check();
        const size_t words = size / 8;
        const size_t stride = std::max<size_t>(1, words / kTextureSignatureMaxSamples);
        for (const size_t offset : {size_t{0}, words > 1 ? (words - 1) * 8 : 0,
                                   words > stride ? stride * 8 : 0, size ? size - 1 : 0}) {
            if (offset < size) { bytes[offset] ^= 0x5a; check(); check(); }
        }
        if (stride > 1) { bytes[8] ^= 0x71; check(); }
    }
    auto bytes = image(1024);
    TextureSignatureState state;
    auto compute = [&] { return cache.signature(bytes); };
    validate_texture_signature(state, 3, compute);
    bytes[0] ^= 1;
    texture_signature_invalidate(state);
    test::require(validate_texture_signature(state, 3, compute) == TextureValidation::changed,
                  "same-swap invalidation detects rewrites with sample cache");
}

int main() {
    test_sample_cache_preserves_signature();
    test_chunked_signature_matches_contiguous();
    test_guest_memory_zero_copy_signature();
    test_same_bytes_same_signature();
    test_change_in_first_middle_last_word_is_detected();
    test_small_and_empty_images();
    test_once_per_swap_gate();
}
