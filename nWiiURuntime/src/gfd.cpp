#include "runtime/gfd.h"

#include <algorithm>
#include <cstring>
#include <set>

#include <zlib.h>

namespace nwii::runtime::gfd {

namespace {

constexpr uint32_t kBlockHeader = 0x20;
constexpr uint32_t kMaxBlocks = 4096;

uint32_t be32(std::span<const uint8_t> b, size_t at) {
    return (uint32_t{b[at]} << 24) | (uint32_t{b[at + 1]} << 16) | (uint32_t{b[at + 2]} << 8) |
           uint32_t{b[at + 3]};
}

struct Block {
    uint32_t type = 0, index = 0;
    size_t data = 0, size = 0;
    bool used = false;
};

}  // namespace

std::vector<Shader> find_shaders(std::span<const uint8_t> bytes) {
    std::vector<Shader> out;
    for (size_t at = 0; at + 0x40 <= bytes.size(); at += 4) {
        if (std::memcmp(bytes.data() + at, "Gfx2", 4) != 0) continue;
        const uint32_t hs = be32(bytes, at + 4);
        if (hs < 0x10 || hs > 0x100 || at + hs + kBlockHeader > bytes.size()) continue;
        std::vector<Block> blocks;
        size_t p = at + hs;
        while (blocks.size() < kMaxBlocks && p + kBlockHeader <= bytes.size() &&
               std::memcmp(bytes.data() + p, "BLK{", 4) == 0) {
            if (be32(bytes, p + 4) != kBlockHeader) break;
            Block b;
            b.type = be32(bytes, p + 16);
            const uint32_t dsz = be32(bytes, p + 20);
            b.index = be32(bytes, p + 28);
            b.data = p + kBlockHeader;
            if (b.data > bytes.size() || dsz > bytes.size() - b.data) break;
            b.size = dsz;
            blocks.push_back(b);
            p = b.data + dsz;
            if (b.type == 1) break;  // end of file block
        }
        if (blocks.empty()) continue;
        for (size_t i = 0; i < blocks.size(); ++i) {
            const Block& h = blocks[i];
            const bool vs = h.type == 3, ps = h.type == 6;
            if (!vs && !ps) continue;
            const uint32_t size_word = vs ? kVsSizeWord : kPsSizeWord;
            const uint32_t ptr_word = vs ? kVsPtrWord : kPsPtrWord;
            if (h.size < (ptr_word + 1) * 4) continue;
            const uint32_t prog_type = vs ? 5 : 7;
            Block* prog = nullptr;  // the program block of the same index that follows
            for (size_t j = i + 1; j < blocks.size(); ++j) {
                if (blocks[j].type == prog_type && blocks[j].index == h.index && !blocks[j].used) {
                    prog = &blocks[j];
                    break;
                }
                if (blocks[j].type == h.type) break;  // the next header of this kind comes first
            }
            if (prog == nullptr) continue;
            Shader s;
            s.pixel = ps;
            s.size_word = size_word;
            s.ptr_word = ptr_word;
            s.index = h.index;
            s.words.resize(ptr_word + 1);
            for (uint32_t w = 0; w < s.words.size(); ++w) s.words[w] = be32(bytes, h.data + w * 4);
            const uint32_t psize = s.words[size_word];
            if (psize == 0 || psize > prog->size) continue;
            s.words[ptr_word] = 0;
            s.program.assign(bytes.begin() + static_cast<std::ptrdiff_t>(prog->data),
                             bytes.begin() + static_cast<std::ptrdiff_t>(prog->data + psize));
            prog->used = true;
            out.push_back(std::move(s));
        }
        at = (p - 4) & ~size_t{3};  // resume after this container's last block
    }
    return out;
}

std::vector<Region> rpx_data_regions(std::span<const uint8_t> rpx) {
    std::vector<Region> out;
    if (rpx.size() < 0x34 || std::memcmp(rpx.data(), "\x7f" "ELF", 4) != 0) return out;
    const uint32_t shoff = be32(rpx, 0x20);
    const uint32_t entsize = (uint32_t{rpx[0x2e]} << 8) | rpx[0x2f];
    const uint32_t count = (uint32_t{rpx[0x30]} << 8) | rpx[0x31];
    if (entsize < 40 || count == 0 || count > 256 || shoff > rpx.size() ||
        uint64_t{count} * entsize > rpx.size() - shoff) {
        return out;
    }
    constexpr uint32_t kAlloc = 2, kExec = 4, kZlib = 0x08000000;
    for (uint32_t i = 0; i < count; ++i) {
        const size_t at = shoff + size_t{i} * entsize;
        const uint32_t type = be32(rpx, at + 4), flags = be32(rpx, at + 8), addr = be32(rpx, at + 12);
        const uint32_t off = be32(rpx, at + 16), size = be32(rpx, at + 20);
        if (type != 1 || (flags & kAlloc) == 0 || (flags & kExec) != 0 || size == 0) continue;
        if (off > rpx.size() || size > rpx.size() - off) continue;
        Region r;
        r.address = addr;
        if ((flags & kZlib) != 0) {
            if (size < 8) continue;
            const uint32_t inflated = be32(rpx, off);
            if (inflated == 0 || inflated > (64u << 20)) continue;
            r.bytes.resize(inflated);
            uLongf got = inflated;
            if (uncompress(r.bytes.data(), &got, rpx.data() + off + 4, size - 4) != Z_OK || got != inflated) continue;
        } else {
            r.bytes.assign(rpx.begin() + off, rpx.begin() + off + size);
        }
        out.push_back(std::move(r));
    }
    return out;
}

std::vector<Shader> find_struct_shaders(std::span<const Region> regions) {
    std::vector<Shader> out;
    std::set<std::pair<std::vector<uint32_t>, std::vector<uint8_t>>> seen;
    const auto program_at = [&](uint32_t ptr, uint32_t size) -> const uint8_t* {
        for (const auto& r : regions) {
            if (ptr >= r.address && uint64_t{ptr} + size <= uint64_t{r.address} + r.bytes.size()) {
                return r.bytes.data() + (ptr - r.address);
            }
        }
        return nullptr;
    };
    std::vector<size_t> order(regions.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return regions[a].address < regions[b].address; });
    for (const size_t ri : order) {
        const auto& r = regions[ri];
        const std::span<const uint8_t> b(r.bytes);
        // GX2 fills unused vertex-shader slots with all-ones (out ids) / 0xFF (semantics): this is what tells a vertex
        // struct from a pixel struct read at the same size/pointer words (11 words apart).
        const auto vs_shape = [&](size_t at) {
            const uint32_t n_out = be32(b, at + 3 * 4), n_sem = be32(b, at + 16 * 4);
            if (n_out > 10 || n_sem > 32) return false;
            for (uint32_t i = n_out; i < 10; ++i) {
                if (be32(b, at + (4 + i) * 4) != 0xFFFFFFFFu) return false;
            }
            for (uint32_t i = n_sem; i < 32; ++i) {
                if (be32(b, at + (17 + i) * 4) != 0xFFu) return false;
            }
            return true;
        };
        for (const bool vs : {true, false}) {
            const uint32_t size_word = vs ? kVsSizeWord : kPsSizeWord;
            const uint32_t ptr_word = vs ? kVsPtrWord : kPsPtrWord;
            const size_t span_bytes = (ptr_word + 1) * 4;
            for (size_t at = 0; at + span_bytes <= b.size(); at += 4) {
                const uint32_t ptr = be32(b, at + ptr_word * 4);
                if (ptr == 0 || (ptr & 0xFF) != 0) continue;
                const uint32_t psize = be32(b, at + size_word * 4);
                if (psize < 8 || psize > 0x10000 || (psize & 7) != 0) continue;
                if (vs) {
                    if (!vs_shape(at)) continue;
                } else {
                    if (be32(b, at + 4 * 4) > 32) continue;
                    // the same words read as a vertex struct 11 words earlier: that reading wins
                    if (at >= 11 * 4 && vs_shape(at - 11 * 4) && be32(b, at - 11 * 4 + 53 * 4) == ptr) continue;
                }
                const uint8_t* prog = program_at(ptr, psize);
                if (prog == nullptr) continue;
                Shader s;
                s.pixel = !vs;
                s.size_word = size_word;
                s.ptr_word = ptr_word;
                s.words.resize(ptr_word + 1);
                for (uint32_t w = 0; w < s.words.size(); ++w) s.words[w] = be32(b, at + w * 4);
                s.words[ptr_word] = 0;
                s.program.assign(prog, prog + psize);
                if (!seen.emplace(s.words, s.program).second) continue;
                out.push_back(std::move(s));
            }
        }
    }
    return out;
}

}  // namespace nwii::runtime::gfd
