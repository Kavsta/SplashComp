// LZ10 / LZ11 decompression on hand-encoded synthetic streams (no game data).
#include "runtime/lz.h"
#include "test_support.h"

#include <algorithm>
#include <cstdio>
#include <vector>

#include <zlib.h>

namespace {
using namespace nwii::runtime::lz;

struct Op {
    bool literal;
    uint8_t byte;
    uint32_t length, disp;
};
Op lit(uint8_t b) { return {true, b, 0, 0}; }
Op ref(uint32_t length, uint32_t disp) { return {false, 0, length, disp}; }

std::vector<uint8_t> encode(const std::vector<Op>& ops, uint32_t size, uint8_t version,
                            bool extended_size = false) {
    std::vector<uint8_t> out{version};
    if (extended_size) {
        out.insert(out.end(), {0, 0, 0});
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(size >> (8 * i)));
    } else {
        for (int i = 0; i < 3; ++i) out.push_back(static_cast<uint8_t>(size >> (8 * i)));
    }
    for (size_t i = 0; i < ops.size(); i += 8) {
        const size_t group = std::min<size_t>(8, ops.size() - i);
        uint8_t flags = 0;
        std::vector<uint8_t> body;
        for (size_t k = 0; k < group; ++k) {
            const Op& op = ops[i + k];
            if (op.literal) {
                body.push_back(op.byte);
                continue;
            }
            flags |= static_cast<uint8_t>(0x80 >> k);
            const uint32_t d = op.disp - 1;
            if (version == 0x10) {
                const uint32_t l = op.length - 3;
                body.push_back(static_cast<uint8_t>((l << 4) | (d >> 8)));
                body.push_back(static_cast<uint8_t>(d));
            } else if (op.length <= 0x10) {
                body.push_back(static_cast<uint8_t>(((op.length - 1) << 4) | (d >> 8)));
                body.push_back(static_cast<uint8_t>(d));
            } else if (op.length <= 0x110) {
                const uint32_t v = op.length - 0x11;
                body.push_back(static_cast<uint8_t>(v >> 4));
                body.push_back(static_cast<uint8_t>(((v & 0xF) << 4) | (d >> 8)));
                body.push_back(static_cast<uint8_t>(d));
            } else {
                const uint32_t v = op.length - 0x111;
                body.push_back(static_cast<uint8_t>(0x10 | (v >> 12)));
                body.push_back(static_cast<uint8_t>(v >> 4));
                body.push_back(static_cast<uint8_t>(((v & 0xF) << 4) | (d >> 8)));
                body.push_back(static_cast<uint8_t>(d));
            }
        }
        out.push_back(flags);
        out.insert(out.end(), body.begin(), body.end());
    }
    return out;
}

std::vector<Op> literals(const std::vector<uint8_t>& bytes) {
    std::vector<Op> ops;
    for (const auto b : bytes) ops.push_back(lit(b));
    return ops;
}

int g_checks = 0;
void check(bool ok, const char* msg) {
    ++g_checks;
    test::require(ok, msg);
}

void L1_literals_only() {
    const std::vector<uint8_t> data{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    const auto r = lz11_decompress(encode(literals(data), 11, 0x11));
    check(r && *r == data, "L1 literal-only LZ11 stream");
}

void L2_short_backref() {
    for (uint32_t len : {3u, 4u, 9u, 16u}) {
        std::vector<Op> ops = literals({'a', 'b', 'c'});
        ops.push_back(ref(len, 3));
        std::vector<uint8_t> want{'a', 'b', 'c'};
        for (uint32_t i = 0; i < len; ++i) want.push_back(want[want.size() - 3]);
        const auto r = lz11_decompress(encode(ops, static_cast<uint32_t>(want.size()), 0x11));
        check(r && *r == want, "L2 short back-reference (3..16)");
    }
}

void L3_medium_backref() {
    for (uint32_t len : {0x11u, 0x42u, 0x110u}) {
        std::vector<Op> ops = literals({1, 2, 3, 4});
        ops.push_back(ref(len, 4));
        std::vector<uint8_t> want{1, 2, 3, 4};
        for (uint32_t i = 0; i < len; ++i) want.push_back(want[want.size() - 4]);
        const auto r = lz11_decompress(encode(ops, static_cast<uint32_t>(want.size()), 0x11));
        check(r && *r == want, "L3 0x11..0x110 length form");
    }
}

void L4_long_backref() {
    for (uint32_t len : {0x111u, 0x500u, 0x10110u}) {
        std::vector<Op> ops = literals({9, 8});
        ops.push_back(ref(len, 2));
        std::vector<uint8_t> want{9, 8};
        for (uint32_t i = 0; i < len; ++i) want.push_back(want[want.size() - 2]);
        const auto r = lz11_decompress(encode(ops, static_cast<uint32_t>(want.size()), 0x11));
        check(r && *r == want, "L4 0x111+ length form");
    }
}

void L5_overlapping_copy() {
    std::vector<Op> ops = literals({7});
    ops.push_back(ref(100, 1));  // distance 1: run of the last byte
    const auto r = lz11_decompress(encode(ops, 101, 0x11));
    check(r && r->size() == 101 && (*r)[100] == 7 && (*r)[50] == 7, "L5 overlapping copy (disp 1)");
}

void L6_extended_size() {
    const std::vector<uint8_t> data{5, 6, 7};
    const auto r = lz11_decompress(encode(literals(data), 3, 0x11, true));
    check(r && *r == data, "L6 size 0 -> 32-bit extended size");
    const std::vector<uint8_t> trunc{0x11, 0, 0, 0, 1};
    check(!lz11_decompress(trunc), "L6b extended size header truncated");
}

void L7_truncated_everywhere() {
    std::vector<Op> ops = literals({1, 2, 3, 4, 5, 6, 7, 8});
    ops.push_back(ref(20, 4));
    ops.push_back(ref(0x200, 8));
    std::vector<uint8_t> want{1, 2, 3, 4, 5, 6, 7, 8};
    for (uint32_t i = 0; i < 20; ++i) want.push_back(want[want.size() - 4]);
    for (uint32_t i = 0; i < 0x200; ++i) want.push_back(want[want.size() - 8]);
    const auto full = encode(ops, static_cast<uint32_t>(want.size()), 0x11);
    check(lz11_decompress(full) == want, "L7 full stream decodes");
    for (size_t cut = 0; cut < full.size(); ++cut) {
        const auto r = lz11_decompress(std::span<const uint8_t>(full).first(cut));
        check(!r, "L7 truncation at every byte offset rejected");
    }
}

void L8_backref_before_start() {
    std::vector<Op> ops = literals({1, 2});
    ops.push_back(ref(3, 5));  // only 2 bytes of history
    check(!lz11_decompress(encode(ops, 5, 0x11)), "L8 back-reference before output start");
}

void L9_size_cap() {
    const auto s = encode(literals({1}), 1, 0x11);
    check(!lz11_decompress(s, 0), "L9 declared size above the cap");
    std::vector<uint8_t> big{0x11, 0xFF, 0xFF, 0xFF};
    check(!lz11_decompress(big, 1 << 20), "L9b 16 MB declared, 1 MB cap");
    // 4 GB extended size must not allocate
    std::vector<uint8_t> huge{0x11, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF};
    check(!lz11_decompress(huge), "L9c 4 GB extended size rejected");
}

void L10_wrapped_probe() {
    const std::vector<uint8_t> data{10, 20, 30, 40, 50};
    const auto stream = encode(literals(data), 5, 0x11);
    std::vector<uint8_t> wrapped(12, 0xAB);  // 12-byte outer header
    wrapped.insert(wrapped.end(), stream.begin(), stream.end());
    check(decompress_wrapped(wrapped) == data, "L10 wrapped header: stream at 0xC");
    check(decompress_wrapped(stream) == data, "L10 unwrapped file: stream at 0");
    for (size_t off : {size_t{4}, size_t{8}}) {
        std::vector<uint8_t> w(off, 0xCD);
        w.insert(w.end(), stream.begin(), stream.end());
        check(decompress_wrapped(w) == data, "L10 stream at 4 / 8");
    }
    std::vector<uint8_t> noise(64);
    for (size_t i = 0; i < noise.size(); ++i) noise[i] = static_cast<uint8_t>(i * 37 + 5);
    check(!decompress_wrapped(noise), "L10 random bytes rejected");
    check(!decompress_wrapped({}), "L10 empty input rejected");
}

void L11_lz10() {
    std::vector<Op> ops = literals({1, 2, 3});
    ops.push_back(ref(3, 3));
    ops.push_back(ref(18, 2));
    std::vector<uint8_t> want{1, 2, 3};
    for (uint32_t i = 0; i < 3; ++i) want.push_back(want[want.size() - 3]);
    for (uint32_t i = 0; i < 18; ++i) want.push_back(want[want.size() - 2]);
    const auto s = encode(ops, static_cast<uint32_t>(want.size()), 0x10);
    check(lz10_decompress(s) == want, "L11 LZ10 basic round trip");
    check(!lz11_decompress(s), "L11 LZ10 stream is not accepted as LZ11");
    check(decompress_wrapped(s) == want, "L11 wrapped probe handles LZ10");
}

void L12_overrun_and_garbage() {
    // a copy that runs past the declared size is damage
    std::vector<Op> ops = literals({1, 2});
    ops.push_back(ref(10, 2));
    check(!lz11_decompress(encode(ops, 5, 0x11)), "L12 copy past the declared size");
    check(!lz11_decompress(std::vector<uint8_t>{0x11}), "L12 header-only stream");
    check(!lz11_decompress(std::vector<uint8_t>{0x12, 0, 0, 0}), "L12 wrong type byte");
    check(lz11_decompress(encode({}, 0, 0x11, true)).value_or(std::vector<uint8_t>{1}).empty(),
          "L12 zero-size output");
}


// ---- lz11_decode_body: the in-game loop semantics (no header, clamp, history)

std::vector<uint8_t> body_of(const std::vector<uint8_t>& stream) {
    return std::vector<uint8_t>(stream.begin() + 4, stream.end());  // 0x11 + 24-bit size
}

// Reference: the hostile-input decoder above, which is independent code.
void B1_body_matches_reference_on_all_forms() {
    uint32_t seed = 12345;
    const auto rnd = [&](uint32_t n) {
        seed = seed * 1103515245u + 12345u;
        return (seed >> 8) % n;
    };
    for (int round = 0; round < 300; ++round) {
        std::vector<Op> ops;
        std::vector<uint8_t> want;
        const int count = 1 + static_cast<int>(rnd(60));
        for (int k = 0; k < count; ++k) {
            if (want.empty() || rnd(3) == 0) {
                const uint8_t b = static_cast<uint8_t>(rnd(256));
                ops.push_back(lit(b));
                want.push_back(b);
                continue;
            }
            uint32_t len;
            switch (rnd(4)) {
            case 0: len = 3 + rnd(14); break;              // hi >= 2 form (3..16)
            case 1: len = 0x11 + rnd(0x100); break;        // hi == 0 form
            case 2: len = 0x111 + rnd(0x800); break;       // hi == 1 form
            default: len = 0x10 + rnd(3); break;           // form boundaries
            }
            const uint32_t max_disp = std::min<uint32_t>(0x1000, static_cast<uint32_t>(want.size()));
            const uint32_t disp = 1 + rnd(max_disp);         // includes overlapping disp < len
            ops.push_back(ref(len, disp));
            for (uint32_t i = 0; i < len; ++i) want.push_back(want[want.size() - disp]);
        }
        const auto stream = encode(ops, static_cast<uint32_t>(want.size()), 0x11);
        const auto ref_out = lz11_decompress(stream);
        const auto body = body_of(stream);
        std::vector<uint8_t> out(want.size());
        const auto r = lz11_decode_body(body, out.data(), out.size(), 0);
        check(ref_out && *ref_out == want, "B1 reference decoder agrees with the model");
        check(r.ok && out == want && r.produced == want.size(),
              "B1 body decode equals the reference (all length forms, overlaps)");
        check(r.consumed == body.size(), "B1 consumed == token bytes");
        check(r.literals + r.references == ops.size(), "B1 token counts");
    }
}

void B2_overrunning_copy_is_clamped() {
    std::vector<Op> ops = literals({1, 2});
    ops.push_back(ref(10, 2));  // 12 bytes, but only 5 are asked for
    const auto body = body_of(encode(ops, 12, 0x11));
    std::vector<uint8_t> out(5);
    const auto r = lz11_decode_body(body, out.data(), 5, 0);
    check(r.ok && out == std::vector<uint8_t>({1, 2, 1, 2, 1}), "B2 copy clamped to out_len");
    check(r.consumed == body.size(), "B2 clamped token still consumed whole");
}

void B3_stops_at_len_before_next_flag() {
    // 8 literals fill one flag group exactly; out_len 8 must not read the next flag
    const auto body = body_of(encode(literals({1, 2, 3, 4, 5, 6, 7, 8, 9}), 9, 0x11));
    std::vector<uint8_t> out(8);
    const auto r = lz11_decode_body(body, out.data(), 8, 0);
    check(r.ok && r.consumed == 9, "B3 stops after the 8th literal, next flag unread");
    const auto r0 = lz11_decode_body(body, out.data(), 0, 0);
    check(r0.ok && r0.consumed == 0, "B3 zero-length output reads nothing");
}

void B4_history_before_output() {
    // a reference 3 bytes before the output start reads the history window
    std::vector<uint8_t> buf{7, 8, 9, 0, 0, 0, 0, 0, 0};
    std::vector<uint8_t> body{0x80, static_cast<uint8_t>((6 - 1) << 4), 2};  // len 6, disp 3
    const auto r = lz11_decode_body(body, buf.data() + 3, 6, 3);
    check(r.ok && buf == std::vector<uint8_t>({7, 8, 9, 7, 8, 9, 7, 8, 9}),
          "B4 reference into history (overlapping)");
    const auto bad = lz11_decode_body(body, buf.data() + 3, 6, 2);
    check(!bad.ok, "B4 reference before the history is rejected");
}

void B5_truncated_source_everywhere() {
    std::vector<Op> ops = literals({1, 2, 3, 4, 5, 6, 7, 8});
    ops.push_back(ref(20, 4));
    ops.push_back(ref(0x200, 8));
    ops.push_back(ref(0x30, 3));
    const uint32_t size = 8 + 20 + 0x200 + 0x30;
    const auto body = body_of(encode(ops, size, 0x11));
    std::vector<uint8_t> out(size);
    check(lz11_decode_body(body, out.data(), size, 0).ok, "B5 full body decodes");
    for (size_t cut = 0; cut < body.size(); ++cut) {
        const auto r = lz11_decode_body(std::span<const uint8_t>(body).first(cut),
                                        out.data(), size, 0);
        check(!r.ok, "B5 truncation at every offset is reported, never overread");
    }
}

void B6_in_place_hazard() {
    // stream {flags 0x10, A B C, ref(len 6, disp 3), 'D'} decoded in one buffer
    const std::vector<uint8_t> body{0x10, 'A', 'B', 'C', 0x50, 0x02, 'D'};
    for (int64_t rel : {int64_t{0}, int64_t{1}, int64_t{-4}, int64_t{40}}) {
        std::vector<uint8_t> out(10);
        const auto r = lz11_decode_body(body, out.data(), 10, 0, rel);
        // rel = src - dst. Reader at token k sits at rel + k; the writer is at
        // produced. The 'D' (index 6) is read after 9 bytes are written.
        const bool overtaken = rel + 6 < 9 && rel + 6 >= 0;
        check(r.hazard == overtaken && r.ok == !overtaken,
              "B6 in-place: hazard exactly when a written byte is read later");
    }
    std::vector<uint8_t> out(10);
    const auto plain = lz11_decode_body(body, out.data(), 10, 0);
    check(plain.ok && !plain.hazard && out[9] == 'D', "B6 no offset: no in-place check");
}

// gzip members made here with zlib's deflate (synthetic bytes only).
std::vector<uint8_t> gzip_member(const std::vector<uint8_t>& raw) {
    z_stream zs{};
    if (deflateInit2(&zs, 6, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) return {};
    std::vector<uint8_t> out(deflateBound(&zs, static_cast<uLong>(raw.size())) + 64);
    zs.next_in = const_cast<Bytef*>(raw.data());
    zs.avail_in = static_cast<uInt>(raw.size());
    zs.next_out = out.data();
    zs.avail_out = static_cast<uInt>(out.size());
    const int rc = deflate(&zs, Z_FINISH);
    out.resize(zs.total_out);
    deflateEnd(&zs);
    return rc == Z_STREAM_END ? out : std::vector<uint8_t>{};
}

void G1_gzip_round_trip() {
    std::vector<uint8_t> raw(300000);
    for (size_t i = 0; i < raw.size(); ++i) raw[i] = static_cast<uint8_t>((i * 7) ^ (i >> 9));
    const auto gz = gzip_member(raw);
    check(!gz.empty() && is_gzip(gz), "G1 synthetic gzip member");
    const auto d = gzip_decompress(gz);
    check(d && *d == raw, "G1 gzip round trip (several inflate chunks)");
    const std::vector<uint8_t> empty;
    const auto e = gzip_decompress(gzip_member(empty));
    check(e && e->empty(), "G1 empty member");
}

void G2_gzip_concatenated_members() {
    const std::vector<uint8_t> a{'T', 'M', 'P', 'K', 1, 2, 3}, b{9, 8, 7, 6};
    auto both = gzip_member(a);
    const auto second = gzip_member(b);
    both.insert(both.end(), second.begin(), second.end());
    std::vector<uint8_t> want = a;
    want.insert(want.end(), b.begin(), b.end());
    const auto d = gzip_decompress(both);
    check(d && *d == want, "G2 concatenated members are joined");
}

void G3_gzip_damage_and_cap() {
    std::vector<uint8_t> raw(5000, 0x41);
    raw[100] = 7;
    const auto gz = gzip_member(raw);
    check(!gzip_decompress(std::vector<uint8_t>{0x1F, 0x8B}).has_value(), "G3 too short");
    auto bad_magic = gz;
    bad_magic[1] = 0x8C;
    check(!is_gzip(bad_magic) && !gzip_decompress(bad_magic), "G3 bad magic refused");
    for (size_t cut = 18; cut < gz.size(); cut += 3) {
        const std::vector<uint8_t> part(gz.begin(), gz.begin() + static_cast<std::ptrdiff_t>(cut));
        check(!gzip_decompress(part).has_value(), "G3 truncated member refused");
    }
    auto corrupt = gz;
    corrupt[gz.size() - 6] ^= 0xFF;  // CRC32 trailer
    check(!gzip_decompress(corrupt).has_value(), "G3 CRC mismatch refused");
    check(!gzip_decompress(gz, 4999).has_value() && gzip_decompress(gz, 5000).has_value(),
          "G3 output cap honoured");
    check(!gzip_decompress(raw).has_value(), "G3 non-gzip bytes refused");
}

}  // namespace

int main() {
    L1_literals_only();
    L2_short_backref();
    L3_medium_backref();
    L4_long_backref();
    L5_overlapping_copy();
    L6_extended_size();
    L7_truncated_everywhere();
    L8_backref_before_start();
    L9_size_cap();
    L10_wrapped_probe();
    L11_lz10();
    L12_overrun_and_garbage();
    B1_body_matches_reference_on_all_forms();
    B2_overrunning_copy_is_clamped();
    B3_stops_at_len_before_next_flag();
    B4_history_before_output();
    B5_truncated_source_everywhere();
    B6_in_place_hazard();
    G1_gzip_round_trip();
    G2_gzip_concatenated_members();
    G3_gzip_damage_and_cap();
    std::printf("lz_test: %d checks passed\n", g_checks);
    return 0;
}
