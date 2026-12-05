#include "runtime/gfd.h"

#include <algorithm>
#include <cstring>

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

}  // namespace nwii::runtime::gfd
