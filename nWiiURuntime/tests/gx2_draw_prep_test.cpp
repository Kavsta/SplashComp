#include "runtime/gx2_draw_prep.h"
#include "runtime/gx2_raster_state.h"
#include "test_support.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <random>
#include <set>
#include <span>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace {
using namespace nwii::runtime;
using namespace nwii::runtime::drawprep;

// Synthetic guest memory with the GuestMemory read shape (big-endian values).
struct FakeMem {
    std::vector<uint8_t> b = std::vector<uint8_t>(1u << 18);
    uint8_t read8(uint32_t a, uint32_t) const { return b[a]; }
    uint16_t read16(uint32_t a, uint32_t) const {
        return static_cast<uint16_t>((b[a] << 8) | b[a + 1]);
    }
    uint32_t read32(uint32_t a, uint32_t) const {
        return (uint32_t{b[a]} << 24) | (uint32_t{b[a + 1]} << 16) |
               (uint32_t{b[a + 2]} << 8) | b[a + 3];
    }
    void write32(uint32_t a, uint32_t v) {
        b[a] = static_cast<uint8_t>(v >> 24);
        b[a + 1] = static_cast<uint8_t>(v >> 16);
        b[a + 2] = static_cast<uint8_t>(v >> 8);
        b[a + 3] = static_cast<uint8_t>(v);
    }
    void read_bytes(uint32_t a, std::span<uint8_t> out, uint32_t) const {
        if (static_cast<uint64_t>(a) + out.size() > b.size())
            throw std::runtime_error("fake fault");
        std::memcpy(out.data(), b.data() + a, out.size());
    }
    void randomise(uint32_t seed) {
        std::mt19937 rng(seed);
        for (auto& x : b) x = static_cast<uint8_t>(rng());
    }
};

// ---- references: copies of the legacy renderer code ----
float ref_half(uint16_t h) {
    const uint32_t sign = (h >> 15) & 1u;
    uint32_t exponent = (h >> 10) & 0x1Fu;
    uint32_t mantissa = h & 0x3FFu;
    float value;
    if (exponent == 0) {
        value = std::ldexp(static_cast<float>(mantissa), -24);
    } else if (exponent == 31) {
        value = mantissa ? std::numeric_limits<float>::quiet_NaN()
                         : std::numeric_limits<float>::infinity();
    } else {
        value = std::ldexp(static_cast<float>(mantissa | 0x400u),
                           static_cast<int>(exponent) - 25);
    }
    return sign ? -value : value;
}

std::vector<uint32_t> ref_indices(const FakeMem& mem, const DrawDesc& d) {
    std::vector<uint32_t> indices(d.count);
    if (!d.indexed) {
        for (uint32_t i = 0; i < d.count; ++i) indices[i] = i + d.offset;
        return indices;
    }
    const uint32_t size = d.index_type == 0 || d.index_type == 4 ? 2u : 4u;
    for (uint32_t i = 0; i < d.count; ++i) {
        const uint32_t a = d.indices + i * size;
        if (d.index_type == 0) {
            indices[i] = mem.read8(a, 0) | (mem.read8(a + 1, 0) << 8);
        } else if (d.index_type == 4) {
            indices[i] = mem.read16(a, 0);
        } else if (d.index_type == 1) {
            indices[i] = mem.read8(a, 0) | (mem.read8(a + 1, 0) << 8) |
                         (mem.read8(a + 2, 0) << 16) |
                         (static_cast<uint32_t>(mem.read8(a + 3, 0)) << 24);
        } else {
            indices[i] = mem.read32(a, 0);
        }
        indices[i] += d.offset;
    }
    return indices;
}

void ref_tri(std::vector<int>& t, uint32_t a, uint32_t b, uint32_t c) {
    t.push_back(static_cast<int>(a));
    t.push_back(static_cast<int>(b));
    t.push_back(static_cast<int>(c));
}
std::vector<int> ref_triangles(uint32_t mode, const std::vector<uint32_t>& s) {
    std::vector<int> t;
    if (mode == 4) {
        for (uint32_t i : s) t.push_back(static_cast<int>(i));
    } else if (mode == 6) {
        for (size_t i = 2; i < s.size(); ++i) {
            if ((i & 1u) == 0) ref_tri(t, s[i - 2], s[i - 1], s[i]);
            else ref_tri(t, s[i - 1], s[i - 2], s[i]);
        }
    } else if (mode == 0x13 || mode == 0x11) {
        for (size_t i = 0; i + 3 < s.size(); i += 4) {
            ref_tri(t, s[i], s[i + 1], s[i + 2]);
            ref_tri(t, s[i], s[i + 2], s[i + 3]);
        }
    } else {
        throw std::runtime_error("unsupported");
    }
    return t;
}

// Legacy per-vertex decode of vertices [0, vertices) (renderer lines ~2000).
std::vector<uint8_t> ref_decode(const FakeMem& mem, const InputFmt& in,
                                uint32_t address, uint32_t stride,
                                uint32_t vertices) {
    const bool narrow = is_narrow_format(in.data_format);
    const uint32_t comps = narrow ? 4u : wide_components(in.data_format);
    const uint32_t pitch = comps * 4;
    std::vector<uint8_t> data(static_cast<size_t>(vertices) * pitch);
    const uint32_t narrow_n = narrow_components(in.data_format);
    for (uint32_t vertex = 0; vertex < vertices; ++vertex) {
        if (!narrow) {
            for (uint32_t c = 0; c < comps; ++c) {
                const uint32_t v = decode_latte_vertex_word(
                    mem.read32(address + vertex * stride + in.offset + c * 4, 0),
                    in.endian);
                std::memcpy(&data[vertex * pitch + c * 4], &v, 4);
            }
            continue;
        }
        const uint32_t base = address + vertex * stride + in.offset;
        for (uint32_t c = 0; c < 4; ++c) {
            float value = c == 3 ? 1.0f : 0.0f;
            if (c >= narrow_n) {
            } else if (in.data_format == 25) {
                const uint32_t packed =
                    decode_latte_vertex_word(mem.read32(base, 0), in.endian);
                const uint32_t bits = c == 3 ? 2u : 10u;
                const uint32_t shift = c * 10u;
                const uint32_t mask = (1u << bits) - 1u;
                const uint32_t raw = (packed >> shift) & mask;
                const int32_t sv =
                    static_cast<int32_t>(raw ^ (1u << (bits - 1))) -
                    static_cast<int32_t>(1u << (bits - 1));
                value = in.is_signed
                    ? (in.num_format == 0
                           ? std::max(-1.0f, static_cast<float>(sv) /
                                                 static_cast<float>((1u << (bits - 1)) - 1u))
                           : static_cast<float>(sv))
                    : (in.num_format == 0
                           ? static_cast<float>(raw) / static_cast<float>(mask)
                           : static_cast<float>(raw));
            } else if (in.data_format == 32 || in.data_format == 16) {
                value = ref_half(mem.read16(base + c * 2, 0));
            } else if (in.data_format == 15 || in.data_format == 31) {
                const uint16_t raw = mem.read16(base + c * 2, 0);
                if (in.num_format == 0) {
                    value = in.is_signed
                                ? std::max(-1.0f, static_cast<int16_t>(raw) / 32767.0f)
                                : raw / 65535.0f;
                } else {
                    value = in.is_signed ? static_cast<float>(static_cast<int16_t>(raw))
                                         : static_cast<float>(raw);
                }
            } else {
                const uint8_t raw = mem.read8(base + c, 0);
                value = in.num_format == 0
                            ? (in.is_signed ? std::max(-1.0f, static_cast<int8_t>(raw) / 127.0f)
                                            : raw / 255.0f)
                            : (in.is_signed ? static_cast<float>(static_cast<int8_t>(raw))
                                            : static_cast<float>(raw));
            }
            std::memcpy(&data[vertex * pitch + c * 4], &value, 4);
        }
    }
    return data;
}

const uint32_t kFormats[] = {13, 14, 29, 30, 47, 48, 34, 35,
                             1,  7,  15, 16, 25, 26, 31, 32};

void test_half_float_all_values() {
    for (uint32_t h = 0; h < 65536; ++h) {
        const float a = half_to_float(static_cast<uint16_t>(h));
        const float b = ref_half(static_cast<uint16_t>(h));
        test::require(std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b),
                      "half_to_float bit-identical to the ldexp reference");
    }
}

void test_decode_matches_legacy_for_every_format() {
    FakeMem mem;
    mem.randomise(7);
    for (uint32_t df : kFormats) {
        for (uint32_t endian = 0; endian < 3; ++endian) {
            for (uint32_t sgn = 0; sgn < 2; ++sgn) {
                for (uint32_t nf = 0; nf < 2; ++nf) {
                    const InputFmt in{df, 4, endian, nf, sgn != 0};
                    const uint32_t stride = 24, address = 0x1000, verts = 40;
                    const auto full = ref_decode(mem, in, address, stride, verts);
                    const uint32_t pitch = stream_pitch(df);
                    // whole buffer, then a sub range [11, 11+17)
                    for (auto [first, count] :
                         {std::pair{0u, verts}, std::pair{11u, 17u}}) {
                        std::vector<uint8_t> out(static_cast<size_t>(count) * pitch, 0);
                        decode_vertices(mem, in, address, stride, verts, first, count,
                                        out.data());
                        test::require(std::memcmp(out.data(), full.data() + first * pitch,
                                                  out.size()) == 0,
                                      "decode (range) == legacy slice, all formats");
                    }
                }
            }
        }
    }
}

void test_decode_clamps_to_available_and_constant_attribute() {
    FakeMem mem;
    mem.randomise(3);
    const InputFmt in{29, 0, 2, 0, false};
    std::vector<uint8_t> out(10 * 8, 0xEE);
    std::fill(out.begin(), out.end(), 0);
    decode_vertices(mem, in, 0x2000, 8, 6, 2, 10, out.data());  // vertices 2..5 exist
    const auto ref = ref_decode(mem, in, 0x2000, 8, 6);
    test::require(std::memcmp(out.data(), ref.data() + 2 * 8, 4 * 8) == 0,
                  "vertices inside the buffer decode");
    for (size_t i = 4 * 8; i < out.size(); ++i)
        test::require(out[i] == 0, "vertices past the buffer stay zero");
    // stride 0: every vertex repeats the one element
    std::vector<uint8_t> c(5 * 8, 0);
    decode_vertices(mem, in, 0x3000, 0, 0, 3, 5, c.data());
    const auto cref = ref_decode(mem, in, 0x3000, 0, 8);
    test::require(std::memcmp(c.data(), cref.data() + 3 * 8, 5 * 8) == 0,
                  "constant attribute replicates the element");
}

void test_invalid_endian_throws() {
    FakeMem mem;
    bool thrown = false;
    try {
        std::vector<uint8_t> out(16);
        decode_vertices(mem, InputFmt{34, 0, 3, 0, false}, 0, 16, 1, 0, 1, out.data());
    } catch (const std::exception&) { thrown = true; }
    test::require(thrown, "invalid endian rejected like the legacy decode");
}

void test_indices_and_minmax_all_types() {
    FakeMem mem;
    mem.randomise(11);
    for (uint32_t type : {0u, 1u, 2u, 4u}) {
        for (uint32_t offset : {0u, 5u, 1000u}) {
            const DrawDesc d{true, 4, 33, type, 0x500, offset};
            std::vector<uint32_t> got;
            const IndexRange r = read_indices(mem, d, got);
            const auto ref = ref_indices(mem, d);
            test::require(got == ref, "indices equal the legacy read");
            test::require(!r.empty && r.min_index == *std::min_element(ref.begin(), ref.end()) &&
                              r.max_index == *std::max_element(ref.begin(), ref.end()),
                          "min/max equal std algorithms (offset = base vertex applied)");
        }
    }
    std::vector<uint32_t> got;
    const DrawDesc seq{false, 4, 9, 0, 0, 100};
    const IndexRange r = read_indices(mem, seq, got);
    test::require(got == ref_indices(mem, seq) && r.min_index == 100 && r.max_index == 108,
                  "non-indexed draw: sequential + base vertex");
    test::require(read_indices(mem, DrawDesc{true, 4, 0, 4, 0, 0}, got).empty,
                  "zero count = empty range");
}

void test_triangles_all_modes_and_rebase() {
    std::mt19937 rng(5);
    for (uint32_t mode : {4u, 6u, 0x13u, 0x11u}) {
        for (size_t n : {0u, 1u, 2u, 3u, 4u, 7u, 8u, 31u}) {
            std::vector<uint32_t> src(n);
            for (auto& v : src) v = 40 + rng() % 200;
            std::vector<uint32_t> out;
            expand_triangles(mode, src, 0, out);
            const auto ref = ref_triangles(mode, src);
            test::require(out.size() == ref.size(), "triangle count");
            for (size_t i = 0; i < out.size(); ++i)
                test::require(out[i] == static_cast<uint32_t>(ref[i]), "triangle list equal");
            expand_triangles(mode, src, 40, out);
            for (size_t i = 0; i < out.size(); ++i)
                test::require(out[i] == static_cast<uint32_t>(ref[i]) - 40, "rebased");
        }
    }
    bool thrown = false;
    try { std::vector<uint32_t> o; expand_triangles(3, {}, 0, o); }
    catch (const std::runtime_error&) { thrown = true; }
    test::require(thrown, "unsupported primitive mode (line strip) throws");
    // tphd: triangle fan and quad strip expand; points / lines are not
    // triangle-expandable (the renderer skips those draws).
    std::vector<uint32_t> o;
    expand_triangles(5, std::vector<uint32_t>{10, 11, 12, 13}, 0, o);
    test::require(o == std::vector<uint32_t>{10, 11, 12, 10, 12, 13},
                  "triangle fan around the first vertex");
    expand_triangles(0x14, std::vector<uint32_t>{0, 1, 2, 3, 4, 5}, 0, o);
    test::require(o == std::vector<uint32_t>{0, 1, 3, 0, 3, 2, 2, 3, 5, 2, 5, 4},
                  "quad strip: two triangles per quad");
    for (uint32_t mode : {1u, 2u, 3u, 0x12u})
        test::require(!triangle_expandable(mode), "points/lines are skipped");
    for (uint32_t mode : {4u, 5u, 6u, 0x11u, 0x13u, 0x14u})
        test::require(triangle_expandable(mode), "triangle modes expand");
}

// tphd-ingame NWIIU_PRIM_LINES: line list / strip / loop as a line list.
void test_lines_expand_to_line_lists() {
    std::vector<uint32_t> o;
    test::require(line_expandable(2) && line_expandable(3) && line_expandable(0x12) &&
                      !line_expandable(1) && !line_expandable(4) && !line_expandable(6),
                  "line modes: 2, 3, 0x12 only");
    expand_lines(2, std::vector<uint32_t>{5, 6, 7, 8, 9}, 0, o);
    test::require(o == std::vector<uint32_t>{5, 6, 7, 8}, "line list: pairs, odd tail dropped");
    expand_lines(3, std::vector<uint32_t>{5, 6, 7, 8}, 0, o);
    test::require(o == std::vector<uint32_t>{5, 6, 6, 7, 7, 8}, "line strip: consecutive pairs");
    expand_lines(0x12, std::vector<uint32_t>{5, 6, 7}, 0, o);
    test::require(o == std::vector<uint32_t>{5, 6, 6, 7, 7, 5}, "line loop: strip + closing pair");
    expand_lines(0x12, std::vector<uint32_t>{5, 6}, 0, o);
    test::require(o == std::vector<uint32_t>{5, 6}, "two-vertex loop: one segment, no duplicate");
    expand_lines(3, std::vector<uint32_t>{5}, 0, o);
    test::require(o.empty(), "one-vertex strip: nothing");
    expand_lines(3, std::vector<uint32_t>{45, 46, 47}, 40, o);
    test::require(o == std::vector<uint32_t>{5, 6, 6, 7}, "strip rebased");
    expand_primitives(2, std::vector<uint32_t>{1, 2, 3, 4}, 0, o);
    test::require(o == std::vector<uint32_t>{1, 2, 3, 4}, "expand_primitives: lines dispatch");
    expand_primitives(6, std::vector<uint32_t>{0, 1, 2, 3}, 0, o);
    test::require(o == std::vector<uint32_t>{0, 1, 2, 2, 1, 3},
                  "expand_primitives: triangle strip dispatch keeps winding");
    bool thrown = false;
    try { expand_lines(1, std::vector<uint32_t>{1, 2}, 0, o); }
    catch (const std::runtime_error&) { thrown = true; }
    test::require(thrown, "points are not a line mode");
    // the raster key bit that selects the line pipeline round-trips the state
    nwii::runtime::RasterState rs;
    rs.has_depth = true; rs.depth_test = true; rs.depth_func = 3; rs.cull = 2;
    const uint64_t key = nwii::runtime::pack_raster_key(rs);
    test::require(!nwii::runtime::raster_key_lines(key), "triangle keys carry no line bit");
    const uint64_t line_key = key | nwii::runtime::kRasterKeyLines;
    test::require(nwii::runtime::raster_key_lines(line_key) && line_key != key &&
                      *nwii::runtime::unpack_raster_key(line_key) == rs &&
                      (line_key & nwii::runtime::kRasterKeyAlphaOff) == 0,
                  "line bit: own pipeline key, raster state unchanged, alpha-off bit free");
}

// Range + rebase renders the same vertices as the full decode for every mode.
void test_range_rebase_equals_full_decode() {
    FakeMem mem;
    mem.randomise(21);
    // indices confined to [20, 70) inside a 128-vertex buffer
    std::mt19937 rng(9);
    for (uint32_t i = 0; i < 64; ++i) {
        const uint16_t v = static_cast<uint16_t>(20 + rng() % 50);
        mem.b[0x800 + i * 2] = static_cast<uint8_t>(v >> 8);
        mem.b[0x800 + i * 2 + 1] = static_cast<uint8_t>(v);
    }
    for (uint32_t mode : {4u, 6u, 0x13u}) {
        for (uint32_t df : kFormats) {
            const DrawDesc d{true, mode, 64, 4, 0x800, 0};
            const InputFmt in{df, 8, 2, 0, false};
            std::vector<uint32_t> src, tri_range, tri_full;
            const IndexRange r = read_indices(mem, d, src);
            expand_triangles(mode, src, r.min_index, tri_range);
            expand_triangles(mode, src, 0, tri_full);
            const uint32_t count = r.max_index - r.min_index + 1;
            const uint32_t pitch = stream_pitch(df);
            std::vector<uint8_t> ranged(count * pitch, 0);
            decode_vertices(mem, in, 0x4000, 32, 128, r.min_index, count, ranged.data());
            const auto full = ref_decode(mem, in, 0x4000, 32, 128);
            for (size_t i = 0; i < tri_full.size(); ++i) {
                test::require(std::memcmp(&ranged[tri_range[i] * pitch],
                                          &full[tri_full[i] * pitch], pitch) == 0,
                              "every triangle corner fetches identical vertex data");
            }
        }
    }
}

void test_read_ranges() {
    FakeMem mem;
    // u16 indices 10..19 with base vertex 5 -> vertices 15..24
    for (uint32_t i = 0; i < 10; ++i) {
        mem.b[0x100 + i * 2] = 0;
        mem.b[0x100 + i * 2 + 1] = static_cast<uint8_t>(10 + i);
    }
    const DrawDesc d{true, 4, 10, 4, 0x100, 5};
    const InputRef pos{0x1000, 64 * 16, 16, 0, 34};   // float4 stride 16
    const InputRef uv{0x4000, 64 * 8, 8, 4, 29};      // float2 at offset 4, stride 8
    const InputRef constant{0x6000, 16, 0, 4, 47};    // stride 0 float3 at +4
    const InputRef small{0x7000, 16 * 4, 4, 0, 26};   // only 16 vertices: clamps
    std::vector<uint32_t> scratch;
    const InputRef inputs[] = {pos, uv, constant, small};
    IndexRange ir;
    const auto r = read_ranges(mem, d, inputs, scratch, &ir);
    test::require(ir.min_index == 15 && ir.max_index == 24, "base vertex in range");
    const std::vector<ByteRange> expect = {
        {0x100, 0x114},                            // index buffer
        {0x1000 + 15 * 16, 0x1000 + 24 * 16 + 16}, // pos
        {0x4000 + 4 + 15 * 8, 0x4000 + 4 + 24 * 8 + 8},
        {0x6004, 0x6004 + 12},
        {0x7000 + 15 * 4, 0x7000 + 15 * 4 + 4},    // clamped to vertex 15 (last)
    };
    test::require(r == expect, "ranges: index buffer + used vertex span per input");
    // instancing does not change the set; non-indexed has no index range
    const DrawDesc seq{false, 4, 6, 0, 0, 2};
    const auto r2 = read_ranges(mem, seq, std::span<const InputRef>(&pos, 1), scratch);
    test::require(r2.size() == 1 && r2[0] == ByteRange{0x1000 + 2 * 16, 0x1000 + 7 * 16 + 16},
                  "non-indexed: vertices [offset, offset+count)");
    // adjacent/overlapping ranges merge
    const InputRef a{0x9000, 1024, 16, 0, 34}, b{0x9000, 1024, 16, 8, 29};
    const InputRef both[] = {a, b};
    const auto r3 = read_ranges(mem, seq, both, scratch);
    test::require(r3.size() == 1, "overlapping input ranges merge");
    test::require(read_ranges_for(DrawDesc{true, 4, 0, 4, 0x100, 0}, IndexRange{}, inputs).empty(),
                  "empty draw reads nothing");
    // ranges cover every byte the decoder reads
    for (const InputRef& in : inputs) {
        test::require(element_bytes(in.data_format) != 0, "element sizes known");
    }
}

void test_stream_cache() {
    FakeMem mem;
    mem.randomise(1);
    StreamCache cache(3, 1u << 20);
    const StreamKey k{0x1000, 16, 0, 34, 2, 0, 0, 0, 8, 8};
    int sigs = 0;
    const auto sig = [&] { ++sigs; return raw_stream_signature(mem, k); };
    test::require(cache.find(k, 1, sig) == nullptr, "cold miss");
    cache.insert(k, std::vector<uint8_t>(128, 7), raw_stream_signature(mem, k), 1);
    sigs = 0;
    test::require(cache.find(k, 1, sig) != nullptr && sigs == 0,
                  "same swap hit does not re-verify");
    test::require(cache.find(k, 2, sig) != nullptr && sigs == 1,
                  "next swap verifies once");
    test::require(cache.find(k, 2, sig) != nullptr && sigs == 1,
                  "and only once per swap");
    // guest rewrites the buffer: the next swap's verification drops the entry
    mem.write32(0x1000 + 3 * 16 + 4, 0xDEADBEEF);
    test::require(cache.find(k, 3, sig) == nullptr && cache.stats().stale == 1,
                  "changed raw bytes invalidate on the next swap");
    // bytes outside the decoded element do not (gaps between elements)
    StreamKey k2{0x1000, 32, 0, 29, 2, 0, 0, 0, 4, 4};  // 8 of every 32 bytes
    cache.insert(k2, std::vector<uint8_t>(32, 1), raw_stream_signature(mem, k2), 3);
    mem.write32(0x1000 + 12, 0x12345678);  // gap bytes
    test::require(cache.find(k2, 4, [&] { return raw_stream_signature(mem, k2); }) != nullptr,
                  "gap bytes are not part of the signature");
    mem.write32(0x1000 + 32, 0x12345678);  // vertex 1 x
    test::require(cache.find(k2, 5, [&] { return raw_stream_signature(mem, k2); }) == nullptr,
                  "element bytes are");
    // eviction by entry count: oldest swap goes first
    for (uint32_t i = 0; i < 5; ++i) {
        StreamKey ki = k; ki.address = 0x8000 + i * 0x100;
        cache.insert(ki, std::vector<uint8_t>(16), i, 10 + i);
    }
    test::require(cache.size() == 3 && cache.stats().evicted >= 2, "entry cap evicts");
    StreamKey newest = k; newest.address = 0x8000 + 4 * 0x100;
    test::require(cache.find(newest, 14, [] { return uint64_t{4}; }) != nullptr,
                  "newest entry survived");
    StreamKey oldest = k; oldest.address = 0x8000;
    test::require(cache.find(oldest, 14, [] { return uint64_t{0}; }) == nullptr,
                  "oldest entry evicted");
    cache.invalidate_all();
    test::require(cache.size() == 0 && cache.bytes() == 0, "invalidate_all empties");
    // byte cap
    StreamCache small(100, 1000);
    for (uint32_t i = 0; i < 10; ++i) {
        StreamKey ki = k; ki.address = i;
        small.insert(ki, std::vector<uint8_t>(200), 0, i);
    }
    test::require(small.bytes() <= 1000, "byte cap respected");
    small.insert(k, std::vector<uint8_t>(900), 0, 99);
    test::require(small.find(k, 99, [] { return uint64_t{0}; }) == nullptr,
                  "a single stream above a quarter of the budget is not cached");
}

void test_shader_span_equivalence() {
    struct SpanMem : FakeMem {
        bool allow_span{true};
        mutable uint64_t reads{}, views{};
        uint32_t read32(uint32_t address, uint32_t pc) const {
            ++reads;
            if (uint64_t{address} + 4 > b.size())
                throw std::runtime_error("fake word fault");
            return FakeMem::read32(address, pc);
        }
        const uint8_t* flat_span(uint32_t address, uint64_t size) const {
            ++views;
            if (!allow_span || size > b.size() || address > b.size() - size)
                return nullptr;
            return b.data() + address;
        }
    } mem;
    struct ScalarMem {
        const SpanMem& mem;
        uint32_t read32(uint32_t address, uint32_t pc) const {
            return mem.read32(address, pc);
        }
    } scalar{mem};
    mem.randomise(93);
    for (const auto layout : {vs_layout, ps_layout, fs_layout}) {
        for (const uint32_t size : {0u, 1u, 3u, 4u, 31u, 256u, 65536u, 65539u}) {
            constexpr uint32_t descriptor = 0x1003, data = 0x10001;
            mem.write32(descriptor + layout.size_offset, size);
            mem.write32(descriptor + layout.data_offset, data);
            const auto reference_hash = shader_component_hash(scalar, descriptor, layout);
            const auto reference_fp = shader_fingerprint(scalar, descriptor, layout);
            for (bool spans : {false, true}) {
                mem.allow_span = spans; mem.reads = 0; mem.views = 0;
                test::require(shader_component_hash(mem, descriptor, layout) == reference_hash &&
                                  shader_fingerprint(mem, descriptor, layout) == reference_fp,
                              "shader spans preserve scalar identities across layouts, unaligned and capped sizes");
                test::require(spans ? mem.reads == 0 : mem.reads > 0,
                              "contiguous shader views avoid scalar reads; missing views fall back");
            }
        }
        mem.write32(0x1003 + layout.size_offset, 64);
        mem.write32(0x1003 + layout.data_offset,
                    static_cast<uint32_t>(mem.b.size() - 8));
        bool scalar_fault = false, span_fault = false;
        try { (void)shader_component_hash(scalar, 0x1003, layout); }
        catch (const std::runtime_error&) { scalar_fault = true; }
        try { (void)shader_component_hash(mem, 0x1003, layout); }
        catch (const std::runtime_error&) { span_fault = true; }
        test::require(scalar_fault && span_fault,
                      "shader spans preserve out-of-range program faults");
    }
}

void test_shader_memo() {
    FakeMem mem;
    mem.randomise(2);
    const ShaderTriple t{0x1000, 0x2000, 0x3000};
    const auto setup = [&](uint32_t desc, const ShaderLayout& l, uint32_t data, uint32_t size) {
        mem.write32(desc + l.size_offset, size);
        mem.write32(desc + l.data_offset, data);
    };
    setup(t.vs, vs_layout, 0x10000, 0x200);
    setup(t.ps, ps_layout, 0x11000, 0x300);
    setup(t.fs, fs_layout, 0x12000, 0x40);
    ShaderMemo memo;
    const uint64_t h0 = memo.resolve(mem, t, 1);
    test::require(h0 == shader_combined_hash(mem, t), "memo value == uncached combined hash");
    test::require(memo.stats().rehashes == 3 && memo.stats().hits == 0, "first draw hashes 3 programs");
    test::require(memo.resolve(mem, t, 1) == h0 && memo.resolve(mem, t, 1) == h0 &&
                      memo.stats().rehashes == 3 && memo.stats().hits == 6,
                  "same programs, same swap: no more hashing");
    // a triple sharing vs/ps with a different fetch shader rehashes only the fetch shader
    const ShaderTriple t2{0x1000, 0x2000, 0x4000};
    setup(t2.fs, fs_layout, 0x13000, 0x40);
    const uint64_t h2 = memo.resolve(mem, t2, 1);
    test::require(memo.stats().rehashes == 4 && h2 == shader_combined_hash(mem, t2) && h2 != h0,
                  "shared programs are reused across triples");
    test::require(memo.resolve(mem, t, 2) == h0 && memo.stats().rehashes == 7,
                  "new swap rehashes once per program");
    // shader object reloaded in place: sampled program word changes -> fingerprint miss
    mem.write32(0x10000, 0xCAFEBABE);
    const uint64_t h1 = memo.resolve(mem, t, 2);
    test::require(h1 != h0 && h1 == shader_combined_hash(mem, t),
                  "rewritten shader data is picked up by the fingerprint");
    // a write the fingerprint cannot see (unsampled word) is caught by invalidate_range
    mem.write32(0x10000 + 4 * 3, 0x11111111);  // word 3 of 128 is not sampled
    test::require(memo.resolve(mem, t, 2) == h1, "unsampled write stays stale inside a swap");
    memo.invalidate_range(0x10000 + 12, 0x10000 + 16);
    const uint64_t h3 = memo.resolve(mem, t, 2);
    test::require(h3 != h1 && h3 == shader_combined_hash(mem, t) && memo.stats().invalidated == 1,
                  "GX2Invalidate shader range drops the entry");
    const size_t before = memo.size();
    memo.invalidate_range(0x50000, 0x50100);
    test::require(memo.size() == before, "unrelated range keeps the entries");
    memo.invalidate_range(t.ps + 0x10, t.ps + 0x14);
    test::require(memo.size() == before - 1, "descriptor range invalidates that program");
    memo.invalidate_all();
    test::require(memo.size() == 0, "invalidate_all");
}

struct Rec { uint32_t mode, buffer, size; };

void test_cache_invalidate_range_and_working_set() {
    StreamCache cache;
    const auto key = [](uint32_t address, uint32_t first, uint32_t count) {
        return StreamKey{address, 16, 0, 34, 2, 0, 0, first, count, 100};
    };
    // 3000 distinct streams stay resident (the harbour working set is thousands)
    for (uint32_t i = 0; i < 3000; ++i) {
        cache.insert(key(0x10000 + i * 0x1000, 0, 4), std::vector<uint8_t>(64), i, 1);
    }
    test::require(cache.size() == 3000 && cache.stats().evicted == 0,
                  "thousands of small streams all stay cached");
    // a write into stream 5's bytes drops only that stream
    cache.invalidate_range(0x10000 + 5 * 0x1000 + 20, 0x10000 + 5 * 0x1000 + 24);
    test::require(cache.size() == 2999, "overlapping stream dropped");
    // a write in the gap past the last element (4 vertices = 64 bytes) keeps it
    cache.invalidate_range(0x10000 + 6 * 0x1000 + 64, 0x10000 + 6 * 0x1000 + 128);
    test::require(cache.size() == 2999, "write past the decoded range keeps the stream");
    // range [first,count) is respected: stream decoded from vertices 10..13
    cache.insert(key(0x2000000, 10, 4), std::vector<uint8_t>(64), 0, 1);
    cache.invalidate_range(0x2000000, 0x2000000 + 10 * 16);
    test::require(cache.size() == 2999 + 1, "bytes before the decoded vertices do not matter");
    cache.invalidate_range(0x2000000 + 10 * 16, 0x2000000 + 10 * 16 + 1);
    test::require(cache.size() == 2999, "first decoded vertex does");
}

void test_cache_byte_cap_evicts_least_recently_used_first() {
    StreamCache cache(1000, 1000);
    const auto key = [](uint32_t a) { return StreamKey{a, 16, 0, 34, 2, 0, 0, 0, 4, 100}; };
    for (uint32_t i = 0; i < 4; ++i) {
        cache.insert(key(i * 0x100), std::vector<uint8_t>(200), i, 1);
    }
    // touch 0 and 1 in swap 2 -> 2 and 3 are the oldest
    test::require(cache.find(key(0), 2, [] { return uint64_t{0}; }) != nullptr, "hit 0");
    test::require(cache.find(key(0x100), 2, [] { return uint64_t{1}; }) != nullptr, "hit 1");
    cache.insert(key(0x400), std::vector<uint8_t>(240), 4, 2);  // 800 + 240 > 1000
    cache.insert(key(0x500), std::vector<uint8_t>(240), 5, 2);
    test::require(cache.bytes() <= 1000, "byte cap holds");
    test::require(cache.find(key(0), 2, [] { return uint64_t{0}; }) != nullptr &&
                      cache.find(key(0x100), 2, [] { return uint64_t{1}; }) != nullptr &&
                      cache.find(key(0x400), 2, [] { return uint64_t{4}; }) != nullptr,
                  "recently used survive");
    test::require(cache.find(key(0x200), 2, [] { return uint64_t{2}; }) == nullptr &&
                      cache.find(key(0x300), 2, [] { return uint64_t{3}; }) == nullptr,
                  "oldest evicted first");
}

void test_invalidate_log_drain() {
    std::array<Rec, 4> ring{};
    uint64_t seen = 0, seq = 0;
    int ranges = 0, alls = 0, unbounded = 0;
    uint32_t last_begin = 0, last_end = 0;
    const auto drain = [&] {
        drain_invalidates(
            seen, seq, ring,
            [&](uint32_t, uint32_t b, uint32_t e) { ++ranges; last_begin = b; last_end = e; },
            [&](uint32_t) { ++alls; }, [&](uint32_t) { ++unbounded; });
    };
    const auto push = [&](Rec r) { ring[seq % ring.size()] = r; ++seq; };
    push({8, 0x1000, 0x100});
    push({1, 0x2000, 0x40});
    drain();
    test::require(ranges == 2 && alls == 0 && last_begin == 0x2000 && last_end == 0x2040,
                  "each pending record delivered once, in order");
    drain();
    test::require(ranges == 2, "nothing delivered twice");
    push({1, 0, 0xFFFFFFFFu});
    push({8, 0x3000, 0});
    drain();
    test::require(alls == 0 && unbounded == 2 && ranges == 2,
                  "unbounded records (size 0 / -1) are counted, not applied");
    for (int i = 0; i < 6; ++i) push({1, 0x10u * i, 4});  // overflows the ring of 4
    ranges = 0;
    drain();
    test::require(alls == 1 && ranges == 0, "lost records invalidate everything");
    push({1, 0x40, 4});
    drain();
    test::require(ranges == 1, "back to ranged after the overflow");
}

// Reference: the pre-LRU StreamCache bookkeeping (linear scan for the least
// (used_swap, tick)), kept test-only to prove the O(1) list picks the same victim.
struct RefCache {
    struct E { size_t size; uint64_t sig, verified, used, tick; };
    size_t max_entries, max_bytes, bytes = 0;
    uint64_t tick = 0, evicted = 0;
    std::map<StreamKey, E> m;
    std::set<StreamKey> dynamic;
    RefCache(size_t e, size_t b) : max_entries(e), max_bytes(b) {}
    bool find(const StreamKey& k, uint64_t swap, uint64_t cur_sig) {
        auto it = m.find(k);
        if (it == m.end()) return false;
        if (dynamic.count(k) || it->second.verified != swap) {
            if (cur_sig != it->second.sig) { dynamic.insert(k); bytes -= it->second.size; m.erase(it); return false; }
            it->second.verified = swap;
        }
        it->second.used = swap;
        it->second.tick = ++tick;
        return true;
    }
    void insert(const StreamKey& k, size_t size, uint64_t sig, uint64_t swap) {
        if (size > max_bytes / 4) return;
        if (auto o = m.find(k); o != m.end()) { bytes -= o->second.size; m.erase(o); }
        bytes += size;
        m.emplace(k, E{size, sig, swap, swap, ++tick});
        while (m.size() > max_entries || bytes > max_bytes) {
            auto v = m.begin();
            for (auto it = m.begin(); it != m.end(); ++it)
                if (std::tie(it->second.used, it->second.tick) < std::tie(v->second.used, v->second.tick)) v = it;
            bytes -= v->second.size;
            m.erase(v);
            ++evicted;
        }
    }
    void invalidate_all() { m.clear(); bytes = 0; }  // dynamic marks survive
    void invalidate_range(uint32_t b, uint32_t e) {
        for (auto it = m.begin(); it != m.end();) {
            const ByteRange r = StreamCache::source_range(it->first);
            if (r.begin < e && b < r.end) { bytes -= it->second.size; it = m.erase(it); }
            else ++it;
        }
    }
};

static void run_lru_equivalence(size_t max_entries, size_t max_bytes, uint32_t seed, int ops) {
    constexpr uint32_t kKeys = 40;
    const auto key = [](uint32_t i) { return StreamKey{0x1000 + i * 0x100, 16, 0, 34, 2, 0, 0, 0, 4, 100}; };
    StreamCache lru(max_entries, max_bytes), scan(max_entries, max_bytes);
    scan.set_lru(false);
    lru.set_lru(true);
    RefCache ref(max_entries, max_bytes);
    std::mt19937 rng(seed);
    uint64_t swap = 1;
    std::array<uint64_t, kKeys> sig{};
    for (int op = 0; op < ops; ++op) {
        if (rng() % 7 == 0) swap += rng() % 3;  // rises, never falls
        const uint32_t k = rng() % kKeys;
        switch (rng() % 8) {
        case 0: case 1: case 2: {  // find; sometimes the bytes changed (stale)
            const uint64_t cur = (rng() % 10 == 0) ? sig[k] + 1 : sig[k];
            const bool r = ref.find(key(k), swap, cur);
            const bool a = lru.find(key(k), swap, [&] { return cur; }) != nullptr;
            const bool b = scan.find(key(k), swap, [&] { return cur; }) != nullptr;
            test::require(r == a && r == b, "find result identical");
            break;
        }
        case 6: {  // review-runtime 2026-12-06: the shared-bytes paths (VTX_VIEW)
            const uint64_t cur = (rng() % 10 == 0) ? sig[k] + 1 : sig[k];
            const bool r = ref.find(key(k), swap, cur);
            const auto a = lru.find_shared(key(k), swap, [&] { return cur; });
            const auto b = scan.find_shared(key(k), swap, [&] { return cur; });
            test::require(r == (a != nullptr) && r == (b != nullptr), "find_shared result identical");
            if (r) break;
            sig[k] = rng();
            const size_t size = 1 + rng() % (max_bytes / 3 + 1);
            auto bytes = std::make_shared<const std::vector<uint8_t>>(size);
            ref.insert(key(k), size, sig[k], swap);
            const bool in = ref.m.count(key(k)) != 0;
            test::require(lru.insert_shared(key(k), bytes, sig[k], swap) == in &&
                              scan.insert_shared(key(k), bytes, sig[k], swap) == in,
                          "insert_shared reports what the cache kept");
            break;
        }
        case 7:
            if (rng() % 4 == 0) {
                const uint32_t lo = 0x1000 + (rng() % kKeys) * 0x100;
                ref.invalidate_range(lo, lo + 0x180);
                lru.invalidate_range(lo, lo + 0x180);
                scan.invalidate_range(lo, lo + 0x180);
                break;
            }
            if (rng() % 16 == 0) {  // GX2Invalidate everything / lost records
                ref.invalidate_all();
                lru.invalidate_all();
                scan.invalidate_all();
                break;
            }
            [[fallthrough]];
        default: {  // insert / replace with a random size
            sig[k] = rng();
            const size_t size = 1 + rng() % (max_bytes / 3 + 1);
            ref.insert(key(k), size, sig[k], swap);
            lru.insert(key(k), std::vector<uint8_t>(size), sig[k], swap);
            scan.insert(key(k), std::vector<uint8_t>(size), sig[k], swap);
            break;
        }
        }
        test::require(lru.size() == ref.m.size() && scan.size() == ref.m.size(), "size identical");
        test::require(lru.bytes() == ref.bytes && scan.bytes() == ref.bytes, "bytes identical");
        test::require(lru.stats().evicted == ref.evicted && scan.stats().evicted == ref.evicted,
                      "eviction count identical");
        for (uint32_t i = 0; i < kKeys; ++i) {
            const bool in = ref.m.count(key(i)) != 0;
            test::require(lru.contains(key(i)) == in && scan.contains(key(i)) == in,
                          "contents (so every victim) identical");
        }
    }
    test::require(ref.evicted > 0, "sequence reached eviction");
}

void test_stream_cache_lru_matches_scan() {
    for (uint32_t seed = 1; seed <= 20; ++seed) {
        run_lru_equivalence(8, 1u << 20, seed, 3000);   // entry cap binds
        run_lru_equivalence(1000, 3000, seed, 3000);    // byte cap binds (evicts several per insert)
        run_lru_equivalence(5, 1500, seed, 3000);       // both
    }
    run_lru_equivalence(1, 1u << 20, 99, 2000);         // cap of one entry
    // an entry above max_bytes/4 is refused and evicts nothing
    StreamCache c(4, 400);
    const StreamKey k{0x1000, 16, 0, 34, 2, 0, 0, 0, 4, 100};
    c.insert(k, std::vector<uint8_t>(101), 1, 1);
    test::require(c.size() == 0 && c.stats().evicted == 0, "oversize refused");
}
}  // namespace

static void test_stream_cache_dynamic_reverify() {
    FakeMem mem;
    mem.randomise(2);
    StreamCache cache(8, 1u << 20);
    const StreamKey k{0x2000, 16, 0, 34, 2, 0, 0, 0, 8, 8};
    int sigs = 0;
    const auto sig = [&] { ++sigs; return raw_stream_signature(mem, k); };
    cache.insert(k, std::vector<uint8_t>(128, 7), raw_stream_signature(mem, k), 1);
    mem.write32(0x2000 + 4, 0x11111111);
    test::require(cache.find(k, 2, sig) == nullptr, "stale at swap boundary");
    // re-decoded entry: now dynamic, verified on EVERY use
    cache.insert(k, std::vector<uint8_t>(128, 8), raw_stream_signature(mem, k), 2);
    sigs = 0;
    test::require(cache.find(k, 2, sig) != nullptr && sigs == 1, "dynamic verifies in same swap");
    test::require(cache.find(k, 2, sig) != nullptr && sigs == 2, "and again");
    mem.write32(0x2000 + 4, 0x22222222);  // CPU rewrites inside the swap
    test::require(cache.find(k, 2, sig) == nullptr, "mid-swap rewrite detected");
}

static void test_translation_cap() {
    test::require(drawprep::parse_translation_cap(nullptr) == 512, "translation cap");
    test::require(drawprep::parse_translation_cap("") == 512, "translation cap");
    test::require(drawprep::parse_translation_cap("abc") == 512, "translation cap");
    test::require(drawprep::parse_translation_cap("100") == 512, "translation cap");
    test::require(drawprep::parse_translation_cap("512") == 512, "translation cap");
    test::require(drawprep::parse_translation_cap("8192") == 8192, "translation cap");
    test::require(drawprep::parse_translation_cap("8192x") == 512, "translation cap");
}

void test_int_bits_matches_legacy_vtx_int() {
    // pmspeed2: NWIIU_VTX_INT reinterpretation (skinning indices) in the range
    // decoder; the Toad bug of VTX_RANGE/VTX_CACHE.
    FakeMem mem;
    mem.randomise(11);
    for (uint32_t df : kFormats) {
        if (!is_narrow_format(df)) continue;
        InputFmt plain{df, 4, 2, 1, false};
        InputFmt ints = plain;
        ints.int_bits = true;
        const uint32_t pitch = stream_pitch(df), verts = 20;
        std::vector<uint8_t> a(verts * pitch), b(verts * pitch);
        decode_vertices(mem, plain, 0x1000, 24, verts, 0, verts, a.data());
        decode_vertices(mem, ints, 0x1000, 24, verts, 0, verts, b.data());
        const uint32_t n = narrow_components(df);
        for (uint32_t v = 0; v < verts; ++v) {
            for (uint32_t c = 0; c < 4; ++c) {
                float f;
                std::memcpy(&f, &a[v * pitch + c * 4], 4);
                uint32_t expect;
                std::memcpy(&expect, &f, 4);
                if (c < n && df != 32 && df != 16) {
                    const int32_t i = static_cast<int32_t>(f);
                    std::memcpy(&expect, &i, 4);
                }
                uint32_t got;
                std::memcpy(&got, &b[v * pitch + c * 4], 4);
                test::require(got == expect, "int_bits reinterprets integer components only");
            }
        }
    }
}

// Same reads as FakeMem but no read_bytes: forces the per-access path.
struct NoBulkMem {
    const FakeMem& m;
    uint8_t read8(uint32_t a, uint32_t p) const { return m.read8(a, p); }
    uint16_t read16(uint32_t a, uint32_t p) const { return m.read16(a, p); }
    uint32_t read32(uint32_t a, uint32_t p) const { return m.read32(a, p); }
};

void test_bulk_path_matches_per_access() {
    FakeMem mem;
    mem.randomise(21);
    const NoBulkMem slow{mem};
    for (uint32_t df : kFormats) {
        for (uint32_t stride : {0u, 12u, 36u}) {
            for (uint32_t sgn = 0; sgn < 2; ++sgn) {
                const InputFmt in{df, 4, 0, sgn, sgn != 0, sgn != 0};
                const uint32_t pitch = stream_pitch(df);
                for (auto [first, count, avail] :
                     {std::tuple{0u, 30u, 30u}, std::tuple{5u, 12u, 30u},
                      std::tuple{20u, 30u, 25u}}) {
                    std::vector<uint8_t> a(count * pitch, 0), b(count * pitch, 0);
                    decode_vertices(mem, in, 0x2000, stride, avail, first, count,
                                    a.data());
                    decode_vertices(slow, in, 0x2000, stride, avail, first, count,
                                    b.data());
                    test::require(a == b, "bulk decode == per-access decode");
                }
            }
        }
    }
    for (uint32_t df : kFormats) {
        for (uint32_t stride : {0u, 20u}) {
            const StreamKey k{0x1000, stride, 4, df, 2, 0, 0, 3, 9, 10};
            const uint64_t base = raw_stream_signature(mem, k);
            test::require(base == raw_stream_signature(mem, k),
                          "bulk stream signature is stable");
            // flip one byte inside the first and the last element it covers
            const uint32_t eb = element_bytes(df);
            const uint32_t first = 0x1000 + 4 + (stride == 0 ? 0 : 3 * stride);
            const uint32_t last =
                stride == 0 ? first : 0x1000 + 4 + 9 * stride;  // limit-1 = 9
            for (uint32_t at : {first, first + eb - 1, last, last + eb - 1}) {
                mem.b[at] ^= 0x5A;
                test::require(raw_stream_signature(mem, k) != base,
                              "bulk stream signature sees a changed byte");
                mem.b[at] ^= 0x5A;
            }
            test::require(raw_stream_signature(mem, k) == base,
                          "bulk stream signature restored");
        }
    }
    // faulting range: bulk read fails, per-access path still decodes
    std::vector<uint8_t> out(4 * 16, 0);
    decode_vertices(mem, InputFmt{32, 0, 0, 0, false}, (1u << 18) - 20, 8, 3, 0, 2,
                    out.data());
    for (uint32_t type : {0u, 1u, 4u, 5u}) {
        for (bool indexed : {false, true}) {
            DrawDesc d{indexed, 4, 50, type, 0x3000, 7};
            std::vector<uint32_t> x, y;
            const IndexRange r1 = read_indices(mem, d, x);
            const IndexRange r2 = read_indices(slow, d, y);
            test::require(x == y && r1.min_index == r2.min_index &&
                              r1.max_index == r2.max_index,
                          "bulk indices == per-access indices");
        }
    }
}

// pmspeed3: span signatures (zero-copy flat view == bulk copy), per-swap memo,
// invalidation and change detection through StreamCache::find.
struct FlatMem : FakeMem {
    const uint8_t* flat_span(uint32_t a, uint64_t n) const {
        return a + n <= b.size() ? b.data() + a : nullptr;
    }
};

struct VisitMem : FakeMem {
    template <class Fn>
    bool visit_bytes(uint32_t a, uint64_t n, uint32_t, Fn&& fn) const {
        // split like pages so chunked folding is exercised
        for (uint64_t d = 0; d < n;) {
            const size_t c = std::min<uint64_t>(n - d, 4096 - ((a + d) & 4095));
            fn(b.data() + a + d, c);
            d += c;
        }
        return true;
    }
};

void test_span_signature_and_memo() {
    {
        VisitMem v;
        v.randomise(8);
        const StreamKey k{0x1010, 36, 4, 32, 2, 0, 0, 1, 300, 400};
        StreamCache c;
        const uint64_t base = c.span_signature(v, k, 1, true);
        test::require(base == c.span_signature(v, k, 2, false),
                      "chunked span signature is stable");
        v.b[0x1010 + 150 * 36 + 9] ^= 4;
        test::require(c.span_signature(v, k, 3, false) != base,
                      "chunked span signature sees a changed byte");
    }
    FlatMem flat;
    flat.randomise(5);
    const FakeMem& copy = flat;  // same bytes, read_bytes path only
    const StreamKey pos{0x1000, 32, 0, 32, 2, 0, 0, 2, 20, 40};
    const StreamKey nrm{0x1000, 32, 12, 32, 2, 0, 0, 2, 20, 40};
    StreamCache c;
    const uint64_t a0 = c.span_signature(flat, pos, 1, false);
    StreamCache c2;
    test::require(a0 == c2.span_signature(copy, pos, 1, false),
                  "zero-copy span signature == bulk-copy span signature");
    c.span_signature(flat, nrm, 1, false);
    test::require(c.stats().span_hashes == 1 && c.stats().span_memo_hits == 1,
                  "attributes of one interleaved span share one hash per swap");
    // a byte inside the attribute changes the signature
    flat.b[0x1000 + 2 * 32 + 5] ^= 1;
    test::require(c.span_signature(flat, pos, 1, false) == a0,
                  "memo keeps the swap's first signature");
    test::require(c.span_signature(flat, pos, 1, true) != a0,
                  "fresh (dynamic) request rehashes and sees the change");
    flat.b[0x1000 + 2 * 32 + 5] ^= 1;
    test::require(c.span_signature(flat, pos, 2, false) == a0,
                  "next swap rehashes (and matches the restored bytes)");
    // invalidate drops the memo
    flat.b[0x1000 + 7 * 32] ^= 0x80;
    c.invalidate_range(0x1000, 0x1100);
    test::require(c.span_signature(flat, pos, 2, false) != a0,
                  "invalidate clears the span memo");
    // find: stale entry is detected through the span signature
    StreamCache d;
    d.insert(pos, {1, 2, 3}, d.span_signature(flat, pos, 3, true), 3);
    uint64_t now = 4;
    const auto sig = [&](bool fresh) {
        return d.span_signature(flat, pos, now, fresh);
    };
    test::require(d.find(pos, 4, sig) != nullptr, "unchanged stream hits");
    flat.b[0x1000 + 3 * 32 + 1] ^= 0xFF;
    now = 5;
    test::require(d.find(pos, 5, sig) == nullptr,
                  "changed stream is stale through the span signature");
}


// ---- pmharden ----

// Memory whose bulk read always faults: decode/index/signature must fall back
// to the per-access reads and give identical output.
struct FaultBulkMem : FakeMem {
    mutable int bulk_calls = 0;
    void read_bytes(uint32_t, std::span<uint8_t>, uint32_t) const {
        ++bulk_calls;
        throw std::runtime_error("synthetic fault");
    }
};

// Procedural memory (no storage): counts bulk reads so the size limit is observable.
struct ProcMem {
    mutable int bulk_calls = 0;
    static uint8_t at(uint32_t a) { return static_cast<uint8_t>((a * 2654435761u) >> 24); }
    uint8_t read8(uint32_t a, uint32_t) const { return at(a); }
    uint16_t read16(uint32_t a, uint32_t) const { return static_cast<uint16_t>(at(a) << 8 | at(a + 1)); }
    uint32_t read32(uint32_t a, uint32_t) const {
        return uint32_t{at(a)} << 24 | uint32_t{at(a + 1)} << 16 | uint32_t{at(a + 2)} << 8 | at(a + 3);
    }
    void read_bytes(uint32_t a, std::span<uint8_t> o, uint32_t) const {
        ++bulk_calls;
        for (size_t i = 0; i < o.size(); ++i) o[i] = at(a + static_cast<uint32_t>(i));
    }
};
struct ProcNoBulk {
    const ProcMem& m;
    uint8_t read8(uint32_t a, uint32_t p) const { return m.read8(a, p); }
    uint16_t read16(uint32_t a, uint32_t p) const { return m.read16(a, p); }
    uint32_t read32(uint32_t a, uint32_t p) const { return m.read32(a, p); }
};

// pmspike NWIIU_SHADER_CONTENT_MEMO: same content at a new address = no rebuild.
void test_content_memo_get() {
    std::unordered_map<uint64_t, std::vector<int>> memo;
    int builds = 0;
    const auto make = [&](int v) { return [&builds, v] { ++builds; return std::vector<int>{v}; }; };
    test::require(content_memo_get(memo, 0xAA, 2, make(1)) == std::vector<int>{1} && builds == 1, "miss builds");
    test::require(content_memo_get(memo, 0xAA, 2, make(9)) == std::vector<int>{1} && builds == 1,
                  "same content hit returns the stored value, no build");
    test::require(content_memo_get(memo, 0xBB, 2, make(2)) == std::vector<int>{2} && builds == 2, "other content builds");
    test::require(content_memo_get(memo, 0xCC, 2, make(3)) == std::vector<int>{3} && memo.size() == 2,
                  "at cap: built, returned, not stored");
    test::require(content_memo_get(memo, 0xCC, 2, make(4)) == std::vector<int>{4} && builds == 4,
                  "an unstored key builds again");
}

// csshaderlist task 4: the shared content memo returns exactly what the copying memo does,
// without copying: a hit is the stored object itself.
void test_content_memo_get_shared() {
    const auto translation = [](uint32_t seed) {
        LatteTranslation t;
        for (uint32_t i = 0; i < 1000; ++i) t.vertex_spirv.push_back(seed * 7919u + i);
        t.fragment_spirv = {seed, seed + 1, seed + 2};
        t.vertex_fetch_blocks = {seed};
        t.cache_key = {seed, ~uint64_t{seed}};
        t.vertex_glsl = "vs" + std::to_string(seed);
        return t;
    };
    std::unordered_map<uint64_t, LatteTranslation> copy_memo;
    std::unordered_map<uint64_t, std::shared_ptr<const LatteTranslation>> share_memo;
    int builds_copy = 0, builds_share = 0;
    const uint64_t contents[] = {0xAA, 0xBB, 0xAA, 0xCC, 0xBB, 0xAA, 0xCC, 0xDD};
    for (const uint64_t c : contents) {
        const auto want = content_memo_get(copy_memo, c, 3, [&] { ++builds_copy; return translation(static_cast<uint32_t>(c)); });
        const auto got = content_memo_get_shared(share_memo, c, 3, [&] { ++builds_share; return translation(static_cast<uint32_t>(c)); });
        test::require(*got == want, "shared memo returns the same translation as the copying memo");
    }
    test::require(builds_copy == builds_share && share_memo.size() == copy_memo.size() && share_memo.size() == 3,
                  "same builds and same stored set (cap 3)");
    const auto a = content_memo_get_shared(share_memo, 0xAA, 3, [&] { ++builds_share; return translation(0); });
    const auto b = content_memo_get_shared(share_memo, 0xAA, 3, [&] { ++builds_share; return translation(0); });
    test::require(a == b && a.get() == share_memo.at(0xAA).get() && a->vertex_glsl == "vs170",
                  "a hit shares the stored object (no copy) and never rebuilds");
    const auto over = content_memo_get_shared(share_memo, 0xEE, 3, [&] { return translation(5); });
    test::require(share_memo.count(0xEE) == 0 && over->cache_key[0] == 5,
                  "at cap: built and returned, not stored");
}

void test_memo_get_capped() {
    std::map<int, int> memo;
    int overflow = -1, built = 0;
    auto make = [&](int v) { return [&, v] { ++built; return v; }; };
    test::require(memo_get_capped(memo, 1, 2, overflow, make(10)) == 10 && memo.size() == 1, "below cap stores");
    test::require(memo_get_capped(memo, 2, 2, overflow, make(20)) == 20 && memo.size() == 2, "fills to cap");
    const int* stored = &memo.at(1);
    test::require(memo_get_capped(memo, 3, 2, overflow, make(30)) == 30 && memo.size() == 2,
                  "at cap: value built, map not grown");
    test::require(&memo_get_capped(memo, 3, 2, overflow, make(31)) == &overflow && overflow == 31 && built == 4,
                  "over-cap miss rebuilds into the overflow slot every time");
    const int before = built;
    test::require(&memo_get_capped(memo, 1, 2, overflow, make(99)) == stored && built == before,
                  "hit at cap returns the stored entry without building and keeps references valid");
    test::require(memo.count(3) == 0, "no eviction and no insertion past the cap");
    // cap 0 caches nothing at all
    std::map<int, int> none;
    test::require(memo_get_capped(none, 5, 0, overflow, make(5)) == 5 && none.empty(), "cap 0 never stores");
}

void test_int_bits_signed_every_format_through_range_and_cache() {
    FakeMem mem;
    mem.randomise(31);
    for (uint32_t df : kFormats) {
        if (!is_narrow_format(df)) continue;
        for (uint32_t sgn = 0; sgn < 2; ++sgn) {
            for (uint32_t numfmt : {1u, 2u}) {  // 1 = INT, 2 = SCALED: both decode un-normalised
                InputFmt plain{df, 4, 2, numfmt, sgn != 0, false};
                InputFmt ints = plain;
                ints.int_bits = true;
                const uint32_t pitch = stream_pitch(df), verts = 12, first = 3, count = 7;
                std::vector<uint8_t> whole_p(verts * pitch), whole_i(verts * pitch);
                decode_vertices(mem, plain, 0x1000, 20, verts, 0, verts, whole_p.data());
                decode_vertices(mem, ints, 0x1000, 20, verts, 0, verts, whole_i.data());
                // range decode (VTX_RANGE) must equal the same slice of the whole decode
                std::vector<uint8_t> rng_i(count * pitch);
                decode_vertices(mem, ints, 0x1000, 20, verts, first, count, rng_i.data());
                test::require(std::memcmp(rng_i.data(), whole_i.data() + first * pitch, count * pitch) == 0,
                              "int range decode == slice of whole decode");
                const uint32_t n = narrow_components(df);
                for (uint32_t v = 0; v < verts; ++v) {
                    for (uint32_t c = 0; c < 4; ++c) {
                        float f;
                        std::memcpy(&f, &whole_p[v * pitch + c * 4], 4);
                        uint32_t want = std::bit_cast<uint32_t>(f), got;
                        if (c < n && df != 32 && df != 16) {
                            // value is already integral for INT/SCALED formats
                            test::require(f == std::floor(f), "non-normalised narrow component is integral");
                            want = static_cast<uint32_t>(static_cast<int32_t>(f));
                        }
                        std::memcpy(&got, &whole_i[v * pitch + c * 4], 4);
                        test::require(got == want, "int_bits: integer register bits for every int format");
                    }
                }
            }
        }
    }
}

void test_bulk_fault_falls_back_identically() {
    FaultBulkMem bad;
    bad.randomise(41);
    const FakeMem& good = bad;
    const NoBulkMem slow{good};
    for (uint32_t df : kFormats) {
        const InputFmt in{df, 4, 0, 1, true, true};
        const uint32_t pitch = stream_pitch(df);
        std::vector<uint8_t> a(10 * pitch), b(10 * pitch);
        decode_vertices(bad, in, 0x800, 24, 40, 5, 10, a.data());
        decode_vertices(slow, in, 0x800, 24, 40, 5, 10, b.data());
        test::require(a == b, "faulting bulk read falls back to per-access decode");
    }
    test::require(bad.bulk_calls > 0, "the bulk path was attempted first");
    for (uint32_t type : {0u, 1u, 4u, 5u}) {
        DrawDesc d{true, 4, 40, type, 0x3000, 3};
        std::vector<uint32_t> x, y;
        const IndexRange r1 = read_indices(bad, d, x);
        const IndexRange r2 = read_indices(slow, d, y);
        test::require(x == y && r1.min_index == r2.min_index && r1.max_index == r2.max_index && !r1.empty,
                      "faulting bulk index read falls back to per-access");
    }
    const StreamKey k{0x1000, 16, 4, 32, 2, 0, 0, 2, 9, 12};
    test::require(raw_stream_signature(bad, k) == raw_stream_signature(slow, k),
                  "signature survives a faulting bulk read");
}

void test_bulk_size_limit_and_edges() {
    ProcMem pm;
    const ProcNoBulk slow{pm};
    // small decode uses exactly one bulk read
    const InputFmt in{13, 0, 0, 0, false};
    std::vector<uint8_t> a(16 * 4), b(16 * 4);
    decode_vertices(pm, in, 0x1000, 8, 16, 0, 16, a.data());
    test::require(pm.bulk_calls == 1, "one bulk read per decode");
    decode_vertices(slow, in, 0x1000, 8, 16, 0, 16, b.data());
    test::require(a == b, "bulk == per-access on procedural memory");
    // above bulk_max_bytes: no bulk read at all
    pm.bulk_calls = 0;
    const uint32_t big = static_cast<uint32_t>(bulk_max_bytes / 16) + 8;
    std::vector<uint8_t> c(static_cast<size_t>(big) * 4), d(static_cast<size_t>(big) * 4);
    decode_vertices(pm, in, 0, 16, big, 0, big, c.data());
    test::require(pm.bulk_calls == 0, "ranges above bulk_max_bytes stay per-access");
    decode_vertices(slow, in, 0, 16, big, 0, big, d.data());
    test::require(c == d, "oversize decode identical");
    // range running off the end of the address space is never bulk-copied
    pm.bulk_calls = 0;
    std::vector<uint8_t> e(4 * 4), f(4 * 4);
    decode_vertices(pm, in, 0xFFFFFFF0u, 4, 4, 0, 4, e.data());
    decode_vertices(slow, in, 0xFFFFFFF0u, 4, 4, 0, 4, f.data());
    test::require(pm.bulk_calls == 1 && e == f, "range ending exactly at 2^32 is fine");
    pm.bulk_calls = 0;
    decode_vertices(pm, in, 0xFFFFFFF8u, 8, 3, 0, 2, e.data());
    test::require(pm.bulk_calls == 0, "range crossing 2^32 skips the bulk copy");
    // zero count: nothing read
    pm.bulk_calls = 0;
    decode_vertices(pm, in, 0x1000, 8, 16, 4, 0, e.data());
    test::require(pm.bulk_calls == 0, "empty decode reads nothing");
    // indexed draw with count 0 / non-indexed: no index reads
    std::vector<uint32_t> idx;
    DrawDesc dd{true, 4, 0, 4, 0x1000, 0};
    test::require(read_indices(pm, dd, idx).empty && pm.bulk_calls == 0, "0 indices -> empty range");
    DrawDesc ni{false, 4, 6, 0, 0, 0};
    const IndexRange r = read_indices(pm, ni, idx);
    test::require(!r.empty && r.min_index == 0 && r.max_index == 5 && pm.bulk_calls == 0,
                  "non-indexed draw covers 0..count-1 without reading");
}

// pmgmem NWIIU_VTX_VIEW: shared-entry view equals the copied bytes and stays
// valid after the entry is evicted; stale detection is unchanged.
void test_stream_cache_view() {
    FakeMem mem;
    mem.randomise(5);
    StreamCache cache(2, 1u << 20);
    const StreamKey k{0x1000, 16, 0, 34, 2, 0, 0, 0, 8, 8};
    const auto sig = [&] { return raw_stream_signature(mem, k); };
    std::vector<uint8_t> bytes(128);
    for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = uint8_t(i * 3 + 1);
    test::require(cache.find_shared(k, 1, sig) == nullptr, "view: cold miss");
    auto fresh = std::make_shared<const std::vector<uint8_t>>(bytes);
    test::require(cache.insert_shared(k, fresh, sig(), 1), "view: inserted");
    auto hit = cache.find_shared(k, 2, sig);
    const auto* copy = cache.find(k, 2, sig);
    test::require(hit != nullptr && copy != nullptr && *hit == *copy &&
                      *hit == bytes && hit == fresh,
                  "view bytes equal the copied bytes and share storage");
    // evict by entry cap while the view is held
    for (uint32_t i = 0; i < 3; ++i) {
        StreamKey ki = k;
        ki.address = 0x8000 + i * 0x100;
        cache.insert(ki, std::vector<uint8_t>(16, uint8_t(i)), i, 5 + i);
    }
    test::require(cache.find(k, 9, [] { return uint64_t{0}; }) == nullptr &&
                      *hit == bytes,
                  "view stays valid after eviction");
    // stale detection unchanged
    cache.insert(k, bytes, sig(), 10);
    mem.write32(0x1000 + 16, 0xCAFEBABE);
    test::require(cache.find_shared(k, 11, sig) == nullptr &&
                      cache.stats().stale >= 1,
                  "view: changed raw bytes are still detected");
}

// pmstreak NWIIU_INSTANCING: CPU de-instancing helpers on synthetic data.
void test_deinstance_helpers() {
    using namespace nwii::runtime::drawprep;
    // 3 vertices (pitch 2) x 2 instances
    const std::vector<uint8_t> vtx{1, 1, 2, 2, 3, 3};
    const auto rep = repeat_stream(vtx, 2);
    test::require(rep == std::vector<uint8_t>({1, 1, 2, 2, 3, 3, 1, 1, 2, 2, 3, 3}),
                  "per-vertex stream repeats once per instance");
    const std::vector<uint8_t> inst{7, 7, 9, 9};  // 2 elements, pitch 2
    const auto spread = spread_instance_stream(inst, 2, 2, 3);
    test::require(spread == std::vector<uint8_t>({7, 7, 7, 7, 7, 7, 9, 9, 9, 9, 9, 9}),
                  "instance element k fills instance k's vertices");
    test::require(spread_instance_stream(inst, 2, 4, 1, 2) ==
                      std::vector<uint8_t>({7, 7, 7, 7, 9, 9, 9, 9}),
                  "divisor two repeats each source element for two instances");
    test::require(spread_instance_stream(inst, 2, 5, 1, 3) ==
                      std::vector<uint8_t>({7, 7, 7, 7, 7, 7, 9, 9, 9, 9}),
                  "partial final divisor group uses the correct source element");
    const std::array<uint32_t, 2> custom{2, 3};
    test::require(instance_divisor(3, 0, custom) == 1 &&
                      instance_divisor(1, 2, custom) == 2 &&
                      instance_divisor(2, 2, custom) == 3,
                  "fetch selector chooses unit or custom divisor");
    test::require(!instance_divisor(0, 2, custom) && !instance_divisor(2, 1, custom) &&
                      !instance_divisor(1, 1, {0, 3}),
                  "unsupported selectors, missing and zero divisors are declined");
    std::vector<uint32_t> idx{0, 1, 2};
    repeat_indices(idx, 3, 2);
    test::require(idx == std::vector<uint32_t>({0, 1, 2, 3, 4, 5}),
                  "triangles copied per instance with a vertex_count offset");
    test::require(!deinstance_fits(1, 3, 3), "one instance needs no expansion");
    test::require(deinstance_fits(5, 100, 300), "small draws expand");
    test::require(!deinstance_fits(4096, 4, 6), "instance cap");
    test::require(!deinstance_fits(2, 1u << 20, 6), "vertex cap");
}

int main() {
    test_content_memo_get();
    test_content_memo_get_shared();
    test_deinstance_helpers();
    test_stream_cache_view();
    test_span_signature_and_memo();
    test_bulk_path_matches_per_access();
    test_int_bits_matches_legacy_vtx_int();
    test_stream_cache_dynamic_reverify();
    test_translation_cap();
    test_memo_get_capped();
    test_int_bits_signed_every_format_through_range_and_cache();
    test_bulk_fault_falls_back_identically();
    test_bulk_size_limit_and_edges();
    test_half_float_all_values();
    test_decode_matches_legacy_for_every_format();
    test_decode_clamps_to_available_and_constant_attribute();
    test_invalid_endian_throws();
    test_indices_and_minmax_all_types();
    test_triangles_all_modes_and_rebase();
    test_lines_expand_to_line_lists();
    test_range_rebase_equals_full_decode();
    test_read_ranges();
    test_stream_cache();
    test_shader_span_equivalence();
    test_shader_memo();
    test_cache_invalidate_range_and_working_set();
    test_cache_byte_cap_evicts_least_recently_used_first();
    test_stream_cache_lru_matches_scan();
    test_invalidate_log_drain();
    return 0;
}
