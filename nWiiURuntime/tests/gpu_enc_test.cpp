// csgpu NWIIU_GPU_ENC: per-encoder / per-pipeline GPU-time aggregation
// (gpu_enc.h) on synthetic encoder samples (no Metal).
#include "runtime/gpu_enc.h"
#include "test_support.h"

#include <string>
#include <vector>

namespace ge = nwii::runtime::gpuenc;
using test::require;

static void test_parse() {
    require(!ge::parse_on(nullptr) && !ge::parse_on("0") && !ge::parse_on("") &&
                !ge::parse_on("11") && ge::parse_on("1"),
            "on parse");
    uint32_t lo = 0, hi = 0;
    require(ge::parse_range("3380-3600", lo, hi) && lo == 3380 && hi == 3600, "range");
    require(!ge::parse_range("3600-3380", lo, hi), "reversed");
    require(!ge::parse_range("3380", lo, hi) && !ge::parse_range(nullptr, lo, hi) &&
                !ge::parse_range("a-b", lo, hi) && !ge::parse_range("1-2x", lo, hi),
            "bad ranges");
}

static ge::Enc render(uint64_t v0, uint64_t v1, uint64_t f0, uint64_t f1,
                      std::vector<std::pair<std::string, uint32_t>> pipes) {
    ge::Enc e;
    e.kind = 'R';
    e.sig = "1280x720 c70 LS";
    e.v0 = v0;
    e.v1 = v1;
    e.f0 = f0;
    e.f1 = f1;
    for (const auto& p : pipes) e.draws += p.second;
    e.pipes = std::move(pipes);
    return e;
}

static void test_enc_times() {
    // vertex 1..2 ms, fragment 1.5..4 ms (TBDR overlap): span 3, vtx 1, frag 2.5
    const auto e = render(1000000, 2000000, 1500000, 4000000, {{"a/b", 2}});
    require(e.start() == 1000000 && e.end() == 4000000, "start/end");
    require(e.span_ms() == 3.0 && e.vtx_ms() == 1.0 && e.frag_ms() == 2.5, "times");
    // unsampled vertex stage (no geometry): span from the fragment stage
    const auto f = render(0, 0, 5000000, 6000000, {});
    require(f.start() == 5000000 && f.span_ms() == 1.0 && f.vtx_ms() == 0.0, "no vertex");
    ge::Enc z;
    require(z.span_ms() == 0.0 && z.frag_ms() == 0.0, "unsampled");
}

static void test_window() {
    ge::Window w;
    for (int i = 0; i < 30; ++i) {
        std::vector<ge::Enc> frame;
        // pass 1: two pipelines, 3 + 1 draws, 4 ms fragment -> 3 / 1 ms
        frame.push_back(render(0 + 1, 1000001, 1000001, 5000001, {{"p1", 3}, {"p2", 1}}));
        // pass 2: p2 alone, 2 ms fragment (solo)
        frame.push_back(render(6000000, 6500000, 6000000, 8000000, {{"p2", 2}}));
        ge::Enc c;
        c.kind = 'C';
        c.sig = "mfx";
        c.v0 = 9000000;
        c.v1 = 10000000;
        frame.push_back(c);
        w.add_frame(frame);
    }
    require(w.full(), "full");
    const std::string enc = w.enc_report(129);
    // span per frame: 5 + 2 + 1 = 8; vtx 1 + 0.5 + 1 (compute counts as vertex slot) = 2.5
    require(enc.rfind("GPU-ENC-WIN swap=129 frames=30 enc=3.0 span=8.00 vtx=2.50 frag=6.00 top=", 0) == 0,
            "enc head: " + enc);
    require(enc.find("R:1280x720 c70 LS:7.00:1.50/6.00:2.0") != std::string::npos, "sig: " + enc);
    require(enc.find("C:mfx:1.00:1.00/0.00:1.0") != std::string::npos, "compute: " + enc);
    const std::string pipe = w.pipe_report(129);
    // p2: 1 (share of pass 1) + 2 (pass 2) = 3 ms est, 3 draws, 2 ms solo; p1: 3 ms, 3 draws
    require(pipe.rfind("GPU-PIPE-WIN swap=129 frames=30 pipes=2 top=", 0) == 0, "pipe head: " + pipe);
    require(pipe.find("p2:3.000:3.0:2.000") != std::string::npos, "p2: " + pipe);
    require(pipe.find("p1:3.000:3.0:0.000") != std::string::npos, "p1: " + pipe);
    w.clear();
    require(!w.full(), "cleared");
}

static void test_store_detail() {
    ge::Store s;
    s.add(5, {render(3000000, 3100000, 3100000, 4000000, {{"x", 2}})});
    s.add(5, {render(1000000, 1100000, 1100000, 2000000, {{"y", 1}})});
    s.add(7, {render(1, 2, 3, 4, {})});
    require(s.take(4).empty(), "nothing at 4");
    auto f5 = s.take(5);
    require(f5.size() == 2, "two encoders at 5");
    require(s.take(5).empty(), "taken once");
    const std::string d = ge::detail_line(5, f5);
    // sorted by GPU start: y's pass first
    require(d == "GE swap=5 n=2 R:1280x720 c70 LS:0.10/0.90:1 R:1280x720 c70 LS:0.10/0.90:2",
            "detail: " + d);
    s.add(6, {render(1, 2, 3, 4, {})});
    require(s.take(8).empty(), "8 empty");
    require(s.take(6).empty() && s.take(7).empty(), "older dropped");
}

static void test_tags() {
    require(ge::thread_enc_tag() == nullptr, "no tag");
    {
        ge::TagScope a("mfx");
        require(std::string(ge::thread_enc_tag()) == "mfx", "tag");
        {
            ge::TagScope b("k");
            require(std::string(ge::thread_enc_tag()) == "k", "nested");
        }
        require(std::string(ge::thread_enc_tag()) == "mfx", "restored");
    }
    require(ge::thread_enc_tag() == nullptr, "cleared");
    ge::thread_pipe_tag() = "0a/0b";
    require(ge::thread_pipe_tag() == "0a/0b", "pipe tag");
    ge::thread_pipe_tag().clear();
}

int main() {
    test_parse();
    test_enc_times();
    test_window();
    test_store_detail();
    test_tags();
    std::puts("gpu_enc_test ok");
    return 0;
}
