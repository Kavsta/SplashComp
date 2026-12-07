#include "runtime/cpu_context.h"
#include "runtime/memory.h"
#include "runtime/ppc_semantics.h"
#include "test_support.h"

#include <bit>
#include <cstdint>

namespace {
using nwii::runtime::CPUContext;
using nwii::runtime::GuestMemory;

double lane(const CPUContext& cpu, uint32_t reg, int which) {
    return std::bit_cast<double>(cpu.fpr[reg][which]);
}

void set(CPUContext& cpu, uint32_t reg, double ps0, double ps1) {
    cpu.fpr[reg][0] = std::bit_cast<uint64_t>(ps0);
    cpu.fpr[reg][1] = std::bit_cast<uint64_t>(ps1);
}

// Espresso writes single-precision scalar results to both paired-single lanes.
// A stale ps1 is invisible until a later paired-single op reads it, so these
// assert the lane explicitly rather than just the arithmetic.
void test_single_precision_writes_both_lanes() {
    CPUContext cpu;
    // poison ps1 of the destination so a missing replication is detectable
    set(cpu, 5, 0.0, -3.0);
    set(cpu, 1, 2.0, 111.0);
    set(cpu, 2, 3.0, 222.0);

    nwii::runtime::ppc::fadds(cpu, 5, 1, 2);
    test::require(lane(cpu, 5, 0) == 5.0, "fadds computes ps0");
    test::require(lane(cpu, 5, 1) == 5.0,
                  "fadds replicates into ps1, it does not leave it stale");

    set(cpu, 5, 0.0, -3.0);
    nwii::runtime::ppc::fsubs(cpu, 5, 2, 1);
    test::require(lane(cpu, 5, 0) == 1.0 && lane(cpu, 5, 1) == 1.0,
                  "fsubs writes both lanes");

    set(cpu, 5, 0.0, -3.0);
    nwii::runtime::ppc::fmuls(cpu, 5, 1, 2);
    test::require(lane(cpu, 5, 0) == 6.0 && lane(cpu, 5, 1) == 6.0,
                  "fmuls writes both lanes");

    set(cpu, 5, 0.0, -3.0);
    nwii::runtime::ppc::fdivs(cpu, 5, 2, 1);
    test::require(lane(cpu, 5, 0) == 1.5 && lane(cpu, 5, 1) == 1.5,
                  "fdivs writes both lanes");

    set(cpu, 5, 0.0, -3.0);
    set(cpu, 3, 4.0, 333.0);
    nwii::runtime::ppc::fmadds(cpu, 5, 1, 3, 2);  // 2*4 + 3
    test::require(lane(cpu, 5, 0) == lane(cpu, 5, 1),
                  "fmadds writes both lanes");

    set(cpu, 5, 0.0, -3.0);
    nwii::runtime::ppc::frsp(cpu, 5, 2);
    test::require(lane(cpu, 5, 0) == 3.0 && lane(cpu, 5, 1) == 3.0,
                  "frsp writes both lanes");
}

// The double-precision forms must NOT replicate; ps1 is left alone.
// lfs and friends load a single and replicate it into both lanes (PPC_LSQE).
void test_single_load_writes_both_lanes() {
    GuestMemory memory;
    memory.map(0x02000000, 0x1000,
               nwii::runtime::MemoryPermissions{true, true, false});
    CPUContext cpu;
    cpu.gpr[3] = 0x02000000;
    // 2.5f big-endian
    memory.write32(0x02000000, 0x40200000, 0);

    set(cpu, 7, 0.0, -9.0);
    nwii::runtime::ppc::lfs(cpu, memory, 7, 3, 0);
    test::require(lane(cpu, 7, 0) == 2.5, "lfs loads ps0");
    test::require(lane(cpu, 7, 1) == 2.5,
                  "lfs replicates into ps1, it does not leave it stale");

    set(cpu, 7, 0.0, -9.0);
    cpu.gpr[4] = 0;
    nwii::runtime::ppc::lfsx(cpu, memory, 7, 3, 4);
    test::require(lane(cpu, 7, 0) == 2.5 && lane(cpu, 7, 1) == 2.5,
                  "lfsx writes both lanes");
}

void test_double_precision_leaves_ps1() {
    CPUContext cpu;
    set(cpu, 5, 0.0, -3.0);
    set(cpu, 1, 2.0, 111.0);
    set(cpu, 2, 3.0, 222.0);

    nwii::runtime::ppc::fadd(cpu, 5, 1, 2);
    test::require(lane(cpu, 5, 0) == 5.0, "fadd computes ps0");
    test::require(lane(cpu, 5, 1) == -3.0,
                  "fadd is double precision and must not touch ps1");
}

// GQRs (tphd 2026-12-07): Twilight Princess HD programs UGQR1/6/7 with
// mtspr and quantizes through them; the old fixed table only knew GQR0/2..5.
GuestMemory gqr_memory() {
    GuestMemory memory;
    memory.map(0x02000000, 0x1000,
               nwii::runtime::MemoryPermissions{true, true, false});
    return memory;
}

void test_default_gqrs_match_cafe_os() {
    CPUContext cpu;
    test::require(cpu.gqr[0] == 0 && cpu.gqr[1] == 0 && cpu.gqr[6] == 0 &&
                      cpu.gqr[7] == 0,
                  "GQR0/1/6/7 start as float");
    test::require(cpu.gqr[2] == 0x40004 && cpu.gqr[3] == 0x50005 &&
                      cpu.gqr[4] == 0x60006 && cpu.gqr[5] == 0x70007,
                  "GQR2..5 start as U8/U16/S8/S16");
    auto memory = gqr_memory();
    cpu.gpr[3] = 0x02000000;
    memory.write8(0x02000000, 0xFF, 0);
    memory.write8(0x02000001, 0x80, 0);
    nwii::runtime::ppc::psq_l(cpu, memory, 1, 3, false, 4, 0);  // S8
    test::require(lane(cpu, 1, 0) == -1.0 && lane(cpu, 1, 1) == -128.0,
                  "default GQR4 loads signed bytes");
}

void test_mtspr_gqr_and_scaled_quantization() {
    CPUContext cpu;
    auto memory = gqr_memory();
    // UGQR7 (SPR 903): load S16 scale 8 (x 2^-8), store S16 scale 8 (x 2^8).
    cpu.gpr[5] = (8u << 24) | (7u << 16) | (8u << 8) | 7u;
    nwii::runtime::ppc::mtspr(cpu, 5, 903);
    test::require(cpu.gqr[7] == cpu.gpr[5], "mtspr UGQR7 writes GQR7");
    nwii::runtime::ppc::mfspr(cpu, 6, 919);
    test::require(cpu.gpr[6] == cpu.gpr[5], "mfspr GQR7 reads it back");
    cpu.gpr[3] = 0x02000000;
    memory.write16(0x02000000, 0x0180, 0);  // 384
    memory.write16(0x02000002, 0xFF00, 0);  // -256
    nwii::runtime::ppc::psq_l(cpu, memory, 2, 3, false, 7, 0);
    test::require(lane(cpu, 2, 0) == 1.5 && lane(cpu, 2, 1) == -1.0,
                  "GQR7 S16 load applies 2^-scale");
    set(cpu, 4, 0.25, -2.0);
    nwii::runtime::ppc::psq_st(cpu, memory, 4, 3, false, 7, 0x10);
    test::require(memory.read16(0x02000010, 0) == 0x0040 &&
                      memory.read16(0x02000012, 0) == 0xFE00,
                  "GQR7 S16 store applies 2^scale");
    // Negative scale (6-bit two's complement 0x3F = -1): load doubles.
    cpu.gqr[1] = (0x3Fu << 24) | (4u << 16);
    memory.write8(0x02000020, 100, 0);
    nwii::runtime::ppc::psq_l(cpu, memory, 3, 3, true, 1, 0x20);
    test::require(lane(cpu, 3, 0) == 200.0 && lane(cpu, 3, 1) == 1.0,
                  "GQR1 U8 load with a negative scale, W=1 fills ps1 with 1.0");
    // Float types ignore the scale (as on Espresso / Cemu).
    cpu.gqr[6] = (5u << 24) | (5u << 8);
    memory.write32(0x02000030, std::bit_cast<uint32_t>(3.0F), 0);
    nwii::runtime::ppc::psq_l(cpu, memory, 5, 3, true, 6, 0x30);
    test::require(lane(cpu, 5, 0) == 3.0, "float GQR type ignores scale");
    // Stores clamp to the integer range after scaling.
    cpu.gqr[6] = (2u << 8) | 4u;  // store U8 scale 2
    set(cpu, 6, 100.0, -5.0);
    nwii::runtime::ppc::psq_st(cpu, memory, 6, 3, false, 6, 0x40);
    test::require(memory.read8(0x02000040, 0) == 255 &&
                      memory.read8(0x02000041, 0) == 0,
                  "U8 store clamps after the scale");
    // psq_lu / psq_stu with a programmed GQR update the base register.
    cpu.gpr[7] = 0x02000000;
    nwii::runtime::ppc::psq_lu(cpu, memory, 8, 7, false, 7, 0x10);
    test::require(cpu.gpr[7] == 0x02000010 && lane(cpu, 8, 0) == 0.25,
                  "psq_lu GQR7 loads and updates the base");
}

void test_ps_res_estimates_both_lanes() {
    CPUContext cpu;
    set(cpu, 7, 2.0, 4.0);
    nwii::runtime::ppc::ps_res(cpu, 5, 7);
    test::require(lane(cpu, 5, 0) > 0.49 && lane(cpu, 5, 0) < 0.51 &&
                      lane(cpu, 5, 1) > 0.249 && lane(cpu, 5, 1) < 0.251,
                  "ps_res estimates 1/x per lane");
    CPUContext scalar;
    set(scalar, 7, 2.0, 4.0);
    nwii::runtime::ppc::fres(scalar, 6, 7);
    test::require(lane(cpu, 5, 0) == lane(scalar, 6, 0),
                  "ps_res lane 0 uses the fres estimate");
}
}

int main() {
    test_single_precision_writes_both_lanes();
    test_single_load_writes_both_lanes();
    test_double_precision_leaves_ps1();
    test_default_gqrs_match_cafe_os();
    test_mtspr_gqr_and_scaled_quantization();
    test_ps_res_estimates_both_lanes();
    return 0;
}
