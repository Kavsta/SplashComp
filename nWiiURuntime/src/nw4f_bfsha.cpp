#include "runtime/nw4f_bfsha.h"

#include "runtime/pm4_shader.h"

#include <algorithm>
#include <cstdio>
#include <map>

namespace nwii::runtime::nw4f {

size_t Archive::count(StageKind kind) const {
    return static_cast<size_t>(std::count_if(
        stages.begin(), stages.end(), [&](const Stage& s) { return s.kind == kind; }));
}

bool Archive::vertex_only() const {
    return count(StageKind::vertex) != 0 && count(StageKind::pixel) == 0;
}

namespace {

constexpr size_t kHeaderSize = 0x28;
constexpr size_t kMaxProgramBytes = 0x10000;
constexpr size_t kMaxStringLength = 4096;

struct Be {
    std::span<const uint8_t> d;
    bool in(size_t pos, size_t size) const {
        return pos <= d.size() && size <= d.size() - pos;
    }
    uint32_t u32(size_t pos) const {
        return (static_cast<uint32_t>(d[pos]) << 24) |
               (static_cast<uint32_t>(d[pos + 1]) << 16) |
               (static_cast<uint32_t>(d[pos + 2]) << 8) | d[pos + 3];
    }
    int32_t s32(size_t pos) const { return static_cast<int32_t>(u32(pos)); }
    // self-relative offset stored at `pos`; nullopt when it leaves the file
    std::optional<size_t> rel(size_t pos) const {
        const int64_t target = static_cast<int64_t>(pos) + s32(pos);
        if (target < 0 || static_cast<uint64_t>(target) > d.size()) {
            return std::nullopt;
        }
        return static_cast<size_t>(target);
    }
};

std::string read_string(const Be& be, size_t field_pos, std::vector<std::string>& warnings,
                        const char* what) {
    const auto at = be.rel(field_pos);
    if (!at || *at < 4 || !be.in(*at - 4, 4)) {
        warnings.push_back(std::string(what) + ": string offset outside file");
        return {};
    }
    const uint32_t len = be.u32(*at - 4);
    if (len > kMaxStringLength || !be.in(*at, len)) {
        warnings.push_back(std::string(what) + ": bad string length");
        return {};
    }
    return std::string(reinterpret_cast<const char*>(be.d.data() + *at), len);
}

}  // namespace

ParseResult parse_bfsha(std::span<const uint8_t> file) {
    ParseResult out;
    const auto fail = [&](std::string message) {
        out.archive.reset();
        out.error = std::move(message);
        return out;
    };
    if (file.size() < kHeaderSize) {
        return fail("file too small for an FSHA header");
    }
    const Be be{file};
    if (file[0] != 'F' || file[1] != 'S' || file[2] != 'H' || file[3] != 'A') {
        return fail("bad magic (not an FSHA archive)");
    }
    const uint8_t major = file[4], minor = file[5];
    if (major != 3 || minor != 5) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "unsupported FSHA version %u.%u.%u.%u", major,
                      minor, file[6], file[7]);
        return fail(buf);
    }
    const uint16_t bom = static_cast<uint16_t>((file[8] << 8) | file[9]);
    if (bom == 0xFFFE) {
        return fail("little-endian FSHA archives are not supported");
    }
    if (bom != 0xFEFF) {
        return fail("bad byte order mark");
    }
    if (be.u32(0x0C) != file.size()) {
        return fail("declared file size does not match (truncated or padded archive)");
    }

    Archive archive;
    std::copy_n(file.begin() + 4, 4, archive.version);
    archive.name = read_string(be, 0x14, out.warnings, "archive name");
    archive.source_path = read_string(be, 0x20, out.warnings, "source path");

    std::map<size_t, size_t> by_record;  // record offset -> stage index
    for (size_t p = kHeaderSize; p + 0x18 <= file.size(); p += 4) {
        const uint8_t tag = file[p];
        if (tag == 0 || tag > 15 || file[p + 1] > 1 || file[p + 2] != 0 ||
            file[p + 3] != 0 || be.u32(p + 4) != 0) {
            continue;
        }
        const uint32_t size = be.u32(p + 8);
        if (size == 0 || size % 8 != 0 || size > kMaxProgramBytes) {
            continue;
        }
        const auto program = be.rel(p + 0x10);
        const auto dl = be.rel(p + 0x14);
        if (!program || !dl || !be.in(*program, size) || !be.in(*dl, 4) ||
            (file[*dl] >> 6) != 3) {
            continue;
        }
        // walk the display list's type-3 packets; padding/others end it
        size_t q = *dl;
        while (be.in(q, 4) && (file[q] >> 6) == 3) {
            const size_t packet = 4 + (static_cast<size_t>((be.u32(q) >> 16) & 0x3FFF) + 1) * 4;
            if (!be.in(q, packet)) {
                break;
            }
            q += packet;
        }
        if (q == *dl) {
            continue;
        }
        Stage stage;
        stage.tag = tag;
        stage.kind = tag == 2 ? StageKind::vertex
                              : tag == 5 ? StageKind::pixel : StageKind::other;
        stage.record_offset = static_cast<uint32_t>(p);
        stage.dl_words = pm4::words_from_be_bytes(file.subspan(*dl, q - *dl));
        stage.program.assign(file.begin() + static_cast<std::ptrdiff_t>(*program),
                             file.begin() + static_cast<std::ptrdiff_t>(*program + size));
        {
            const size_t after = *program + size;
            const size_t n = std::min(kProgramTail, file.size() - after);
            stage.tail.assign(file.begin() + static_cast<std::ptrdiff_t>(after),
                              file.begin() + static_cast<std::ptrdiff_t>(after + n));
        }
        by_record[p] = archive.stages.size();
        archive.stages.push_back(std::move(stage));
    }
    if (archive.stages.empty()) {
        return fail("no shader stages found");
    }

    // program table: (VS record, 0, 0, PS record or 0) quadruples
    std::vector<Program> programs;
    for (size_t q = kHeaderSize; q + 0x10 <= file.size(); q += 4) {
        const auto vs = be.rel(q);
        if (!vs || be.s32(q) <= 0 || be.u32(q + 4) != 0 || be.u32(q + 8) != 0) {
            continue;
        }
        const auto vit = by_record.find(*vs);
        if (vit == by_record.end() || archive.stages[vit->second].kind != StageKind::vertex) {
            continue;
        }
        int64_t pixel = -1;
        if (be.u32(q + 0xC) != 0) {
            const auto ps = be.rel(q + 0xC);
            if (!ps) {
                continue;
            }
            const auto pit = by_record.find(*ps);
            if (pit == by_record.end() ||
                archive.stages[pit->second].kind != StageKind::pixel) {
                continue;
            }
            pixel = static_cast<int64_t>(pit->second);
        }
        const Program program{static_cast<uint32_t>(vit->second), pixel};
        programs.push_back(program);
    }
    std::sort(programs.begin(), programs.end(), [](const Program& a, const Program& b) {
        return a.vertex != b.vertex ? a.vertex < b.vertex : a.pixel < b.pixel;
    });
    programs.erase(std::unique(programs.begin(), programs.end()), programs.end());
    archive.programs = std::move(programs);
    out.archive = std::move(archive);
    return out;
}

}  // namespace nwii::runtime::nw4f
