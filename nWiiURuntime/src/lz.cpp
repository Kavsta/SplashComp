#include "runtime/lz.h"

#include <algorithm>
#include <cstring>

#include <zlib.h>

namespace nwii::runtime::lz {

namespace {

// Shared decoder. `version` 0x10 or 0x11.
std::optional<std::vector<uint8_t>> decode(std::span<const uint8_t> in,
                                           uint8_t version, size_t max_output) {
    if (in.size() < 4 || in[0] != version) {
        return std::nullopt;
    }
    size_t pos = 4;
    uint64_t size = static_cast<uint64_t>(in[1]) | (static_cast<uint64_t>(in[2]) << 8) |
                    (static_cast<uint64_t>(in[3]) << 16);
    if (size == 0) {
        if (in.size() < 8) {
            return std::nullopt;
        }
        size = static_cast<uint64_t>(in[4]) | (static_cast<uint64_t>(in[5]) << 8) |
               (static_cast<uint64_t>(in[6]) << 16) |
               (static_cast<uint64_t>(in[7]) << 24);
        pos = 8;
    }
    if (size > max_output) {
        return std::nullopt;
    }
    std::vector<uint8_t> out;
    out.reserve(static_cast<size_t>(size));
    const auto need = [&](size_t n) { return in.size() - pos >= n; };
    while (out.size() < size) {
        if (!need(1)) {
            return std::nullopt;
        }
        const uint8_t flags = in[pos++];
        for (int bit = 0; bit < 8 && out.size() < size; ++bit) {
            if ((flags & (0x80u >> bit)) == 0) {
                if (!need(1)) {
                    return std::nullopt;
                }
                out.push_back(in[pos++]);
                continue;
            }
            if (!need(2)) {
                return std::nullopt;
            }
            const uint32_t b0 = in[pos], b1 = in[pos + 1];
            uint32_t length, disp;
            if (version == 0x10) {
                length = (b0 >> 4) + 3;
                disp = ((b0 & 0xF) << 8 | b1) + 1;
                pos += 2;
            } else if ((b0 >> 4) == 0) {
                if (!need(3)) {
                    return std::nullopt;
                }
                length = (((b0 & 0xF) << 4) | (b1 >> 4)) + 0x11;
                disp = (((b1 & 0xF) << 8) | in[pos + 2]) + 1;
                pos += 3;
            } else if ((b0 >> 4) == 1) {
                if (!need(4)) {
                    return std::nullopt;
                }
                length = (((b0 & 0xF) << 12) | (b1 << 4) | (in[pos + 2] >> 4)) + 0x111;
                disp = (((in[pos + 2] & 0xF) << 8) | in[pos + 3]) + 1;
                pos += 4;
            } else {
                length = (b0 >> 4) + 1;
                disp = (((b0 & 0xF) << 8) | b1) + 1;
                pos += 2;
            }
            if (disp > out.size()) {
                return std::nullopt;  // reference before the start
            }
            // a copy may run past the declared size: that is damage
            if (out.size() + length > size) {
                return std::nullopt;
            }
            const size_t from = out.size() - disp;
            for (uint32_t i = 0; i < length; ++i) {
                out.push_back(out[from + i]);  // overlapping copies repeat
            }
        }
    }
    return out;
}

}  // namespace

std::optional<std::vector<uint8_t>> lz10_decompress(std::span<const uint8_t> data,
                                                    size_t max_output) {
    return decode(data, 0x10, max_output);
}

std::optional<std::vector<uint8_t>> lz11_decompress(std::span<const uint8_t> data,
                                                    size_t max_output) {
    return decode(data, 0x11, max_output);
}

Lz11BodyResult lz11_decode_body(std::span<const uint8_t> src, uint8_t* out,
                                size_t out_len, size_t history,
                                std::optional<int64_t> src_minus_dst) {
    Lz11BodyResult r;
    const bool in_place = src_minus_dst.has_value();
    const int64_t rel = src_minus_dst.value_or(0);
    // True when source bytes [pos, pos+n) include one already overwritten.
    const auto clobbered = [&](size_t pos, size_t n, size_t produced) {
        if (!in_place) {
            return false;
        }
        const int64_t lo = rel + static_cast<int64_t>(pos);
        return lo < static_cast<int64_t>(produced) &&
               lo + static_cast<int64_t>(n) > 0;
    };
    const uint8_t* in = src.data();
    const size_t in_size = src.size();
    size_t pos = 0;
    size_t produced = 0;
    uint32_t flags = 0;
    int bits = 0;
    while (produced < out_len) {
        if (bits == 0) {
            if (pos >= in_size) {
                return r;
            }
            if (clobbered(pos, 1, produced)) {
                r.hazard = true;
                return r;
            }
            flags = in[pos++];
            bits = 8;
        }
        if ((flags & 0x80u) == 0) {
            if (pos >= in_size) {
                return r;
            }
            if (clobbered(pos, 1, produced)) {
                r.hazard = true;
                return r;
            }
            out[produced++] = in[pos++];
            ++r.literals;
        } else {
            if (in_size - pos < 2) {
                return r;
            }
            const uint32_t b0 = in[pos];
            const uint32_t hi = b0 >> 4;
            const size_t token = hi == 0 ? 3 : hi == 1 ? 4 : 2;
            if (clobbered(pos, std::min(token, in_size - pos), produced)) {
                r.hazard = true;
                return r;
            }
            size_t length;
            size_t disp;
            if (hi == 0) {
                if (in_size - pos < 3) {
                    return r;
                }
                length = (((b0 & 0xF) << 4) | (in[pos + 1] >> 4)) + 0x11;
                disp = (((in[pos + 1] & 0xFu) << 8) | in[pos + 2]) + 1;
                pos += 3;
            } else if (hi == 1) {
                if (in_size - pos < 4) {
                    return r;
                }
                length = (((b0 & 0xF) << 12) | (uint32_t{in[pos + 1]} << 4) |
                          (in[pos + 2] >> 4)) + 0x111;
                disp = (((in[pos + 2] & 0xFu) << 8) | in[pos + 3]) + 1;
                pos += 4;
            } else {
                length = hi + 1;
                disp = (((b0 & 0xF) << 8) | in[pos + 1]) + 1;
                pos += 2;
            }
            if (disp > produced + history) {
                return r;
            }
            if (length > out_len - produced) {
                length = out_len - produced;  // the loaders clamp, not reject
            }
            uint8_t* to = out + produced;
            const uint8_t* from = to - disp;
            if (disp >= length) {
                std::memcpy(to, from, length);
            } else {
                for (size_t i = 0; i < length; ++i) {
                    to[i] = from[i];  // overlapping copies repeat
                }
            }
            produced += length;
            ++r.references;
        }
        flags <<= 1;
        --bits;
    }
    r.ok = true;
    r.consumed = pos;
    r.produced = produced;
    return r;
}

std::optional<std::vector<uint8_t>> decompress_wrapped(std::span<const uint8_t> data,
                                                       size_t max_output) {
    for (const size_t offset : {size_t{0xC}, size_t{8}, size_t{4}, size_t{0}}) {
        if (data.size() <= offset) {
            continue;
        }
        const auto rest = data.subspan(offset);
        if (rest[0] == 0x11) {
            if (auto r = lz11_decompress(rest, max_output)) {
                return r;
            }
        } else if (rest[0] == 0x10) {
            if (auto r = lz10_decompress(rest, max_output)) {
                return r;
            }
        }
    }
    return std::nullopt;
}

bool is_gzip(std::span<const uint8_t> data) {
    return data.size() >= 18 && data[0] == 0x1F && data[1] == 0x8B && data[2] == 8;
}

std::optional<std::vector<uint8_t>> gzip_decompress(std::span<const uint8_t> data,
                                                    size_t max_output) {
    if (!is_gzip(data)) return std::nullopt;
    z_stream zs{};
    if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK) return std::nullopt;
    std::vector<uint8_t> out;
    std::vector<uint8_t> chunk(size_t{1} << 16);
    size_t pos = 0;
    bool ok = false;
    while (true) {
        zs.next_in = const_cast<Bytef*>(data.data() + pos);
        const size_t avail = std::min<size_t>(data.size() - pos, 1u << 30);
        zs.avail_in = static_cast<uInt>(avail);
        zs.next_out = chunk.data();
        zs.avail_out = static_cast<uInt>(chunk.size());
        const int rc = inflate(&zs, Z_NO_FLUSH);
        pos += avail - zs.avail_in;
        const size_t produced = chunk.size() - zs.avail_out;
        if (out.size() + produced > max_output) break;
        out.insert(out.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(produced));
        if (rc == Z_STREAM_END) {
            // another member follows (concatenated gzip): continue with it
            if (pos < data.size() && is_gzip(data.subspan(pos))) {
                if (inflateReset(&zs) != Z_OK) break;
                continue;
            }
            ok = true;
            break;
        }
        if (rc != Z_OK && rc != Z_BUF_ERROR) break;
        if (rc == Z_BUF_ERROR && produced == 0) break;  // truncated: no progress possible
    }
    inflateEnd(&zs);
    if (!ok) return std::nullopt;
    return out;
}

}  // namespace nwii::runtime::lz
