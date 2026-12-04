#include "runtime/metalfx_upscale.h"
#include "runtime/gx2_scan_convert.h"
#include "test_support.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
using namespace nwii::runtime::metalfx;

void test_parse() {
    test::require(!parse_enabled(nullptr), "unset = off");
    test::require(!parse_enabled(""), "empty = off");
    test::require(!parse_enabled("1"), "1 is not metalfx");
    test::require(!parse_enabled("MetalFX"), "case sensitive");
    test::require(parse_enabled("metalfx"), "metalfx = on");
    test::require(parse_scale(nullptr) == 2 && parse_scale("") == 2 && parse_scale("1") == 2 &&
                      parse_scale("5") == 2 && parse_scale("x") == 2,
                  "bad scale = 2");
    test::require(parse_scale("3") == 3 && parse_scale("4") == 4 && parse_scale("2") == 2, "2..4");
}

void test_sharpness_parse() {
    test::require(parse_lod_bias(nullptr, 2) == 0.0f && parse_lod_bias("", 2) == 0.0f &&
                      parse_lod_bias("0", 2) == 0.0f && parse_lod_bias("x", 2) == 0.0f,
                  "lod bias unset/0/junk = none");
    test::require(parse_lod_bias("auto", 2) == -1.0f && parse_lod_bias("1", 2) == -1.0f,
                  "auto at 2x = log2(1/2) = -1");
    test::require(parse_lod_bias("auto", 4) == -2.0f, "auto at 4x = -2");
    test::require(parse_lod_bias("-0.5", 2) == -0.5f && parse_lod_bias("-9", 2) == -4.0f,
                  "explicit value, clamped to -4..4");
    test::require(biased_lod(0.25f, -1.0f, 2) == -0.75f, "bias adds on mipmapped samplers");
    test::require(biased_lod(0.25f, -1.0f, 0) == 0.25f, "no mip chain: unchanged");
    test::require(biased_lod(-31.9f, -1.0f, 1) == -32.0f, "total stays in GX2 range");
    test::require(parse_color_mode(nullptr) == ColorMode::perceptual &&
                      parse_color_mode("linear") == ColorMode::perceptual &&
                      parse_color_mode("srgb") == ColorMode::srgb,
                  "colour mode: srgb or perceptual");
    test::require(parse_sharpen(nullptr) == 0.0f && parse_sharpen("abc") == 0.0f &&
                      parse_sharpen("0.3") == 0.3f && parse_sharpen("7") == 1.0f &&
                      parse_sharpen("-1") == 0.0f,
                  "sharpen 0..1");
}

std::vector<uint8_t> test_image(uint32_t W, uint32_t H) {
    std::vector<uint8_t> src(static_cast<size_t>(W) * H * 4);
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            uint8_t* p = &src[(static_cast<size_t>(y) * W + x) * 4];
            p[0] = static_cast<uint8_t>(x * 255 / (W - 1));          // ramp
            p[1] = x < W / 2 ? 40 : 200;                             // step edge
            p[2] = static_cast<uint8_t>(128.0 + 40.0 * std::sin(x * 0.7) * std::cos(y * 0.5));  // soft texture
            p[3] = static_cast<uint8_t>(x * 7 + y);                  // alpha pattern
        }
    }
    return src;
}

void test_sharpen_reference() {
    test::require(sharpen_channel(0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 1.0f) == 0.5f, "flat stays flat");
    test::require(sharpen_channel(0.6f, 0.5f, 0.5f, 0.5f, 0.5f, 0.0f) == 0.6f, "strength 0 = identity");
    // a local peak is pushed but never beyond the neighbourhood max (no halo)
    const float p = sharpen_channel(0.55f, 0.5f, 0.5f, 0.5f, 0.6f, 1.0f);
    test::require(p > 0.55f && p <= 0.6f, "peak sharpened, clamped to local max");
    constexpr uint32_t W = 40, H = 24;
    const auto src = test_image(W, H);
    const auto same = sharpen_rgba8_reference(src.data(), W, H, 0.0f);
    test::require(same == src, "strength 0: image unchanged");
    const auto out = sharpen_rgba8_reference(src.data(), W, H, 0.5f);
    bool alpha_ok = true, in_range = true, changed = false;
    for (size_t i = 0; i < out.size(); i += 4) {
        alpha_ok &= out[i + 3] == src[i + 3];
        changed |= out[i + 2] != src[i + 2];
    }
    for (uint32_t y = 1; y + 1 < H; ++y) {
        for (uint32_t x = 1; x + 1 < W; ++x) {
            const size_t i = (static_cast<size_t>(y) * W + x) * 4 + 1;
            in_range &= out[i] >= 40 && out[i] <= 200;  // step: no over/undershoot
        }
    }
    test::require(alpha_ok, "alpha copied");
    test::require(in_range, "step edge: no ringing");
    test::require(changed, "soft texture gets sharpened");
}

void test_scaler() {
    if (!available()) {
        std::printf("metalfx unavailable here: scaler part skipped\n");
        return;
    }
    constexpr uint32_t W = 96, H = 54, S = 2;
    std::vector<uint8_t> src(static_cast<size_t>(W) * H * 4);
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            uint8_t* p = &src[(static_cast<size_t>(y) * W + x) * 4];
            p[0] = static_cast<uint8_t>(x * 255 / (W - 1));  // horizontal ramp
            p[1] = x < W / 2 ? 0 : 255;                      // hard vertical edge
            p[2] = static_cast<uint8_t>(y * 255 / (H - 1));
            p[3] = 255;
        }
    }
    Spatial s;
    test::require(!s.ready(), "not ready before configure");
    std::vector<uint8_t> out;
    test::require(!s.upscale(src.data(), out), "upscale before configure fails");
    test::require(!s.configure(0, H, W * S, H * S), "zero input rejected");
    test::require(!s.configure(W, H, W - 1, H), "downscale rejected");
    test::require(s.configure(W, H, W * S, H * S), "configure 2x");
    test::require(s.ready(), "ready");
    test::require(s.upscale(src.data(), out), "upscale ok");
    test::require(out.size() == static_cast<size_t>(W) * S * H * S * 4, "output size");
    auto px = [&](uint32_t x, uint32_t y, int c) { return out[(static_cast<size_t>(y) * W * S + x) * 4 + c]; };
    // ramp stays monotone (allow a small ringing tolerance) and keeps its range
    test::require(px(2, 20, 0) < 40 && px(W * S - 3, 20, 0) > 215, "ramp range kept");
    // the hard edge stays an edge: left of it dark, right of it bright
    test::require(px(W / 2 * S - 6, 40, 1) < 60 && px(W / 2 * S + 6, 40, 1) > 195, "edge kept sharp");
    // opaque in, opaque out
    test::require(px(10, 10, 3) == 255 && px(W * S - 1, H * S - 1, 3) == 255, "alpha preserved");
    // second frame through the same scaler (resources reused)
    std::vector<uint8_t> out2;
    test::require(s.upscale(src.data(), out2) && out2 == out, "deterministic on a second frame");
    // reconfigure to 3x
    test::require(s.configure(W, H, W * 3, H * 3), "reconfigure 3x");
    test::require(s.upscale(src.data(), out) && out.size() == static_cast<size_t>(W) * 3 * H * 3 * 4,
                  "3x output size");

    // pm-mfx: sharpen pass on the GPU equals the CPU reference applied to the
    // plain scaler output (+-1 for float rounding).
    test::require(s.configure(W, H, W * S, H * S), "plain 2x again");
    std::vector<uint8_t> plain;
    test::require(s.upscale(src.data(), plain), "plain upscale");
    const auto img = test_image(W, H);
    std::vector<uint8_t> plain2, sharp;
    test::require(s.upscale(img.data(), plain2), "plain upscale of test image");
    Spatial sh;
    test::require(sh.configure(W, H, W * S, H * S, Options{ColorMode::perceptual, 0.6f}),
                  "configure with sharpen");
    test::require(sh.upscale(img.data(), sharp), "sharpened upscale");
    const auto ref = sharpen_rgba8_reference(plain2.data(), W * S, H * S, 0.6f);
    int worst = 0;
    for (size_t i = 0; i < ref.size(); ++i) {
        worst = std::max(worst, std::abs(int(ref[i]) - int(sharp[i])));
    }
    std::printf("sharpen GPU vs CPU reference: max diff %d\n", worst);
    test::require(worst <= 1, "GPU sharpen kernel matches the CPU reference");
    test::require(sharp != plain2, "sharpen changes the image");
    const auto& t = sh.last_timing();
    test::require(t.gpu_ms > 0.0 && t.upload_ms >= 0.0 && t.readback_ms >= 0.0, "timings filled");

    // pm-mfx zero-copy: the IOSurface ring holds the same image as the copy
    // path (BGRA in the surface, RGBA after read_surface), with and without
    // the sharpen pass; slots rotate through the ring.
    test::require(parse_zerocopy("1") && !parse_zerocopy(nullptr) && !parse_zerocopy("0") &&
                      !parse_zerocopy("11"),
                  "zero-copy switch");
    test::require(next_surface(0) == 1 && next_surface(kSurfaceRing - 1) == 0, "ring wraps");
    for (const float k : {0.0f, 0.6f}) {
        Spatial copy_path, zero;
        test::require(copy_path.configure(W, H, W * S, H * S, Options{ColorMode::perceptual, k}),
                      "copy path configure");
        test::require(zero.configure(W, H, W * S, H * S,
                                     Options{ColorMode::perceptual, k, true}),
                      "zero-copy configure");
        test::require(zero.surface_mode() && !copy_path.surface_mode(), "ring only when asked");
        std::vector<uint8_t> want, got;
        test::require(copy_path.upscale(img.data(), want), "copy path upscale");
        const int a = zero.upscale_to_surface(img.data());
        const int b = zero.upscale_to_surface(img.data());
        test::require(a >= 0 && b == static_cast<int>(next_surface(static_cast<uint32_t>(a))),
                      "consecutive frames use consecutive slots");
        test::require(zero.surface(static_cast<uint32_t>(b)) != nullptr, "slot has a pixel buffer");
        test::require(zero.read_surface(static_cast<uint32_t>(b), got), "read the surface back");
        int d = 0;
        for (size_t i = 0; i < want.size() && i < got.size(); ++i) {
            d = std::max(d, std::abs(int(want[i]) - int(got[i])));
        }
        std::printf("zero-copy vs copy path (sharpen %.1f): max diff %d\n", k, d);
        test::require(got.size() == want.size() && d <= 1, "zero-copy output equals the copy path");
        std::vector<uint8_t> via_upscale;
        test::require(zero.upscale(img.data(), via_upscale) && via_upscale.size() == want.size(),
                      "upscale() still works in ring mode");
    }

    // csperf NWIIU_UPSCALE_DEFER: each call presents the previous call's frame
    // (complete), the first call its own; frames A, A, B for inputs A, B, C.
    test::require(parse_defer("1") && !parse_defer(nullptr) && !parse_defer("0"), "defer switch");
    for (const float k : {0.0f, 0.6f}) {
        std::vector<uint8_t> ia = img, ib(img.size()), ic(img.size());
        for (size_t i = 0; i < img.size(); ++i) {
            ib[i] = static_cast<uint8_t>(255 - img[i]);
            ic[i] = static_cast<uint8_t>(img[i] / 2);
        }
        for (size_t i = 3; i < img.size(); i += 4) ib[i] = ic[i] = 255;
        Spatial ref, def;
        test::require(ref.configure(W, H, W * S, H * S, Options{ColorMode::perceptual, k}) &&
                          def.configure(W, H, W * S, H * S,
                                        Options{ColorMode::perceptual, k, true, true}),
                      "defer configure");
        std::vector<uint8_t> wa, wb, got;
        test::require(ref.upscale(ia.data(), wa) && ref.upscale(ib.data(), wb), "reference frames");
        auto same = [&](int slot, const std::vector<uint8_t>& want) {
            if (slot < 0 || !def.read_surface(static_cast<uint32_t>(slot), got) ||
                got.size() != want.size()) return false;
            for (size_t i = 0; i < want.size(); ++i)
                if (std::abs(int(want[i]) - int(got[i])) > 1) return false;
            return true;
        };
        const int s1 = def.upscale_to_surface(ia.data());
        test::require(same(s1, wa), "defer: first call shows its own frame");
        const int s2 = def.upscale_to_surface(ib.data());
        test::require(s2 == s1 && same(s2, wa), "defer: second call repeats the first frame");
        const int s3 = def.upscale_to_surface(ic.data());
        test::require(s3 == static_cast<int>(next_surface(static_cast<uint32_t>(s1))) && same(s3, wb),
                      "defer: third call shows the second frame (complete)");
        std::vector<uint8_t> via;
        test::require(def.upscale(ia.data(), via) && via.size() == wa.size(),
                      "copy upscale after a deferred frame drains it");
    }

    // srgb colour mode: hardware sRGB decode + linear scaler; output stays the
    // sRGB-encoded frame (flat colour in = same colour out).
    std::vector<uint8_t> flat(static_cast<size_t>(W) * H * 4);
    for (size_t i = 0; i < flat.size(); i += 4) {
        flat[i] = 180; flat[i + 1] = 90; flat[i + 2] = 30; flat[i + 3] = 255;
    }
    Spatial sr;
    test::require(sr.configure(W, H, W * S, H * S, Options{ColorMode::srgb, 0.3f}), "srgb mode");
    std::vector<uint8_t> fo;
    test::require(sr.upscale(flat.data(), fo), "srgb upscale");
    const size_t mid = (static_cast<size_t>(H) * W * S + W) * 4;  // centre pixel
    test::require(std::abs(fo[mid] - 180) <= 2 && std::abs(fo[mid + 1] - 90) <= 2 &&
                      std::abs(fo[mid + 2] - 30) <= 2,
                  "srgb mode keeps the encoded colour");
}

// pm-mfx step 3: GPU-input path (shared device). The input pass + scaler must
// give what the CPU path gives: CPU encode_raw_to_srgb_rgba8 of an RG11B10F
// frame -> upscale_to_surface. Synthetic gradients plus an inf/NaN block.
void test_gpu_input() {
    test::require(gpu_input_eligible(true, true, true, 2, true), "all preconditions = on");
    test::require(!gpu_input_eligible(false, true, true, 2, true), "gate off");
    test::require(!gpu_input_eligible(true, false, true, 2, true), "needs the zero-copy ring");
    test::require(!gpu_input_eligible(true, true, false, 2, true), "needs the shared device");
    test::require(!gpu_input_eligible(true, true, true, 1, true), "1x: nothing to scale");
    test::require(!gpu_input_eligible(true, true, true, 2, false), "unsupported scan transfer");
    if (!available()) {
        std::printf("metalfx unavailable here: GPU-input part skipped\n");
        return;
    }
    constexpr uint32_t W = 96, H = 54, S = 2;
    const size_t n = static_cast<size_t>(W) * H;
    std::vector<uint8_t> raw(n * 4);
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            uint32_t r = x * 1000 / (W - 1);                 // 0 .. ~1.5 (1.0 = 960)
            uint32_t g = (x < W / 3 ? 300u : 900u) + y * 2;  // hard edge
            uint32_t b = (x + y) * 470 / (W + H);            // 10-bit, 1.0 = 480
            if (x < 6 && y < 6) {                            // inf / NaN corner
                r = 31u << 6;
                g = (31u << 6) | 1u;
                b = 0;
            }
            const uint32_t w = (r & 0x7FFu) | ((g & 0x7FFu) << 11) | ((b & 0x3FFu) << 22);
            std::memcpy(&raw[(static_cast<size_t>(y) * W + x) * 4], &w, 4);
        }
    }
    const auto encoded = nwii::runtime::encode_raw_to_srgb_rgba8(
        nwii::runtime::HostFormat::r11g11b10f, 4, raw.data(), n);
    Spatial plain;
    test::require(plain.upscale_texture_to_surface(reinterpret_cast<void*>(1), true) == -1,
                  "no shared device: GPU input refused");
    for (const float k : {0.0f, 0.3f}) {
        Spatial cpu, gpu;
        test::require(cpu.configure(W, H, W * S, H * S, Options{ColorMode::perceptual, k, true}),
                      "CPU-input zero-copy configure");
        test::require(gpu.use_default_device_for_test() && gpu.shared_device(), "shared device");
        test::require(gpu.configure(W, H, W * S, H * S, Options{ColorMode::perceptual, k, true}) &&
                          gpu.surface_mode(),
                      "GPU-input configure");
        void* tex = gpu.make_test_texture(W, H, 1, raw.data());
        test::require(tex != nullptr, "RG11B10F test texture");
        std::vector<uint8_t> want, got;
        const int a = cpu.upscale_to_surface(encoded.data());
        const int b = gpu.upscale_texture_to_surface(tex, true);
        test::require(a >= 0 && b >= 0, "both paths ran");
        test::require(cpu.read_surface(static_cast<uint32_t>(a), want) &&
                          gpu.read_surface(static_cast<uint32_t>(b), got) && want.size() == got.size(),
                      "read both rings");
        int d = 0;
        size_t off = 0;
        for (size_t i = 0; i < want.size(); ++i) {
            const int e = std::abs(int(want[i]) - int(got[i]));
            off += e != 0;
            d = std::max(d, e);
        }
        std::printf("GPU input vs CPU encode (sharpen %.1f): max diff %d, %zu/%zu bytes differ\n", k,
                    d, off, want.size());
        test::require(d <= 2, "GPU input pass + scaler equals the CPU encode path");
        test::require(gpu.last_timing().upload_ms == 0.0 && gpu.last_timing().readback_ms == 0.0,
                      "no upload, no readback");
        // RGBA8 source without encode = plain copy of the values
        const auto img = test_image(W, H);
        void* t8 = gpu.make_test_texture(W, H, 0, img.data());
        const int c = cpu.upscale_to_surface(img.data());
        const int e = gpu.upscale_texture_to_surface(t8, false);
        test::require(c >= 0 && e >= 0 && cpu.read_surface(static_cast<uint32_t>(c), want) &&
                          gpu.read_surface(static_cast<uint32_t>(e), got),
                      "RGBA8 copy input");
        d = 0;
        for (size_t i = 0; i < want.size(); ++i) {
            d = std::max(d, std::abs(int(want[i]) - int(got[i])));
        }
        test::require(d <= 1, "RGBA8 GPU input equals the CPU upload");
        void* small = gpu.make_test_texture(W - 1, H, 0, img.data());
        test::require(gpu.upscale_texture_to_surface(small, false) == -1, "too small source refused");
        Spatial::release_test_texture(small);
        Spatial::release_test_texture(t8);
        Spatial::release_test_texture(tex);
    }

    // cspresent: GPU input + NWIIU_UPSCALE_DEFER. Inputs A, B, C show frames
    // A, A, B (each complete), equal to the waiting GPU-input path's frames.
    for (const float k : {0.0f, 0.3f}) {
        const auto ia = test_image(W, H);
        std::vector<uint8_t> ib(ia.size()), ic(ia.size());
        for (size_t i = 0; i < ia.size(); ++i) {
            ib[i] = static_cast<uint8_t>(255 - ia[i]);
            ic[i] = static_cast<uint8_t>(ia[i] / 2);
        }
        for (size_t i = 3; i < ia.size(); i += 4) ib[i] = ic[i] = 255;
        Spatial ref, def;
        test::require(ref.use_default_device_for_test() && def.use_default_device_for_test(),
                      "defer: shared devices");
        test::require(ref.configure(W, H, W * S, H * S, Options{ColorMode::perceptual, k, true}) &&
                          def.configure(W, H, W * S, H * S,
                                        Options{ColorMode::perceptual, k, true, true}),
                      "defer: GPU-input configure");
        void* ta = def.make_test_texture(W, H, 0, ia.data());
        void* tb = def.make_test_texture(W, H, 0, ib.data());
        void* tc = def.make_test_texture(W, H, 0, ic.data());
        void* ra = ref.make_test_texture(W, H, 0, ia.data());
        void* rb = ref.make_test_texture(W, H, 0, ib.data());
        test::require(ta && tb && tc && ra && rb, "defer: test textures");
        std::vector<uint8_t> wa, wb, got;
        const int r1 = ref.upscale_texture_to_surface(ra, false);
        test::require(r1 >= 0 && ref.read_surface(static_cast<uint32_t>(r1), wa), "ref A");
        const int r2 = ref.upscale_texture_to_surface(rb, false);
        test::require(r2 >= 0 && ref.read_surface(static_cast<uint32_t>(r2), wb), "ref B");
        auto same = [&](int slot, const std::vector<uint8_t>& want) {
            if (slot < 0 || !def.read_surface(static_cast<uint32_t>(slot), got) ||
                got.size() != want.size()) return false;
            for (size_t i = 0; i < want.size(); ++i)
                if (std::abs(int(want[i]) - int(got[i])) > 1) return false;
            return true;
        };
        const int s1 = def.upscale_texture_to_surface(ta, false);
        test::require(same(s1, wa), "GPU-input defer: first call shows its own frame");
        const int s2 = def.upscale_texture_to_surface(tb, false);
        test::require(s2 == s1 && same(s2, wa), "GPU-input defer: second call repeats the first");
        const int s3 = def.upscale_texture_to_surface(tc, false);
        test::require(s3 == static_cast<int>(next_surface(static_cast<uint32_t>(s1))) &&
                          same(s3, wb),
                      "GPU-input defer: third call shows the second frame (complete)");
        test::require(def.last_timing().upload_ms == 0.0 && def.last_timing().readback_ms == 0.0,
                      "GPU-input defer: no upload, no readback");
        // a CPU-input frame after a deferred GPU one drains it first
        const int s4 = def.upscale_to_surface(ia.data());
        test::require(s4 >= 0, "CPU input after a deferred GPU-input frame");
        for (void* t : {ta, tb, tc, ra, rb}) Spatial::release_test_texture(t);
    }
}
}  // namespace

int main() {
    test_parse();
    test_sharpness_parse();
    test_sharpen_reference();
    test_scaler();
    test_gpu_input();
    return 0;
}
