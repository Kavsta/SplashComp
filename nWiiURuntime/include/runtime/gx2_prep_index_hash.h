#pragma once

#include "runtime/env_cache.h"
#include "runtime/gx2_prep_draw.h"

#define XXH_INLINE_ALL
#include "third_party/xxhash.h"
#undef XXH_INLINE_ALL

namespace nwii::runtime::prepdraw {

inline bool fast_index_hash_enabled() {
    const char* value = NWII_CACHED_GETENV("NWIIU_PREP_INDEX_HASH");
    return value != nullptr && value[0] == '1' && value[1] == '\0';
}

// The digest is local to the prepared draw cache. Mix both halves and the
// length into the same key as the shader, draw fields and buffer metadata.
inline void add_index_hash(KeyBuilder& key, const uint8_t* bytes, size_t size) {
    const auto digest = XXH3_128bits(bytes, size);
    key.word(0x494E444558000001ull);
    key.word(size);
    key.word(digest.low64);
    key.word(digest.high64);
}

}  // namespace nwii::runtime::prepdraw
