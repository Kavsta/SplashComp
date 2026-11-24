#include "runtime/gx2_texture_signature.h"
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

int main() {
    test_same_bytes_same_signature();
    test_change_in_first_middle_last_word_is_detected();
    test_small_and_empty_images();
    test_once_per_swap_gate();
}
