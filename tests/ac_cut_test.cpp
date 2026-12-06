// Assetto Corsa's mod, the cut's pure parts (src/games/ac/mod_cut_logic.h): the live eye tracker learning the frame's side
// passes and then telling each eye's scene part from its post on a frame shaped as the live game's (session-20261206-115644:
// the depth-only pass, R11G11B10F and R32F side passes, the downsample chain, the scene's return, the resolve that starts
// the post), the frames that don't match (the scene after the post, a third eye, single-span stereo), the cut's maths
// (whole-image and mip-level viewports, what is kept), the eyes' rects for a few image sizes as the layer lays them out,
// the A/B schedule, which span is which eye, the settings. With AC_PROBE_LOG set to a probe log, its described frames are
// replayed through the tracker and each eye's post start printed (a local check, not part of the suite's verdict).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "games/ac/mod_cut_logic.h"
#include "quad/views4_layout.h"
#include "test_util.h"

using namespace acmod;

namespace {

constexpr uint32_t kR16 = 10, kR11 = 26, kR32 = 41, kRGBA8 = 28, kD32 = 40;

Target tex(uint32_t w, uint32_t h, uint32_t format, uint32_t samples, int id) {
    Target t;
    t.resource = reinterpret_cast<const void*>(static_cast<uintptr_t>(0x1000 + id * 16));
    t.width = w;
    t.height = h;
    t.format = format;
    t.samples = samples;
    return t;
}

// One pass of a synthetic frame: its colour target (or none), depth (or none), colour count.
struct PassSpec {
    bool colour = true;
    Target c;
    bool depth = false;
    Target d;
    uint32_t colours = 1;
};

struct Frame {
    std::vector<std::pair<bool, PassSpec>> items;  // (true: a clear of the depth in .d) or a pass
    void clear(const Target& d) {
        PassSpec p;
        p.d = d;
        items.push_back({true, p});
    }
    void pass(const Target& c, const Target* d = nullptr) {
        PassSpec p;
        p.c = c;
        p.depth = d != nullptr;
        if (d)
            p.d = *d;
        items.push_back({false, p});
    }
    void depth_only(const Target& d) {
        PassSpec p;
        p.colour = false;
        p.depth = true;
        p.d = d;
        items.push_back({false, p});
    }
};

// The live game's frame at the image size W x H: the frame's head (shadows, cube maps: other sizes), two eyes, the
// mirror's tail. `secondScene`: frames 3-4's extra scene return after an R32F side pass.
Frame live_frame(uint32_t W, uint32_t H, bool secondScene = true) {
    Frame f;
    const Target scene = tex(W, H, kR16, 4, 1), depth = tex(W, H, kD32, 4, 2);
    f.pass(tex(3840, 2160, kRGBA8, 1, 3));
    f.depth_only(tex(4096, 4096, kD32, 1, 4));
    f.pass(tex(512, 512, kR16, 1, 5), &depth);  // (another size: not a scene group)
    for (int eye = 0; eye < 2; ++eye) {
        f.clear(depth);
        f.pass(scene, &depth);
        f.depth_only(depth);
        f.pass(tex(W, H, kR11, 1, 10));
        for (uint32_t k = 1, w = W / 2, h = H / 2; w >= 1 && h >= 1 && k < 12; ++k, w /= 2, h /= 2)
            f.pass(tex(w, h, kR11, 1, 20 + static_cast<int>(k)));
        if (secondScene) {
            f.pass(tex(W, H, kR32, 1, 11));
            f.pass(scene, &depth);
            f.pass(tex(W * 7 / 10, H * 7 / 10, kR32, 1, 12));
            f.pass(tex(32, 32, kR16, 1, 13));
        }
        f.pass(scene, &depth);
        // The post: the game's resolve, then ~a dozen passes at the full, half and smaller sizes, ending 8-bit.
        f.pass(tex(W, H, kR16, 1, 40));
        f.pass(tex(W, H, kR32, 1, 41));
        f.pass(tex(W, H, kR16, 1, 42));
        f.pass(tex((W + 1) / 2, (H + 1) / 2, kR16, 1, 43));
        f.pass(tex((W + 1) / 2, (H + 1) / 2, kR11, 1, 44));
        f.pass(tex(128, 103, kRGBA8, 1, 45));
        f.pass(tex(W, H, kRGBA8, 1, 46));
        f.pass(tex(W, H, kR16, 1, 47));
        f.pass(tex(W, H, kRGBA8, 1, 48 + eye));
    }
    f.pass(tex(3840, 2160, kRGBA8, 1, 3));
    return f;
}

struct Outcome {
    std::vector<int> postAt;  // the item index where each eye's post started
    bool matches = true;
    std::string mismatch;
    uint32_t sceneItems = 0;  // items seen in a scene part
};

Outcome run(Tracker& t, const Frame& f, uint32_t viewportsPerScenePass = 1) {
    Outcome o;
    t.begin_frame();
    for (size_t i = 0; i < f.items.size(); ++i) {
        const PassSpec& p = f.items[i].second;
        if (f.items[i].first) {
            t.depth_clear(p.d);
            continue;
        }
        const BindKind kind = bind_kind(p.colour, p.c, p.depth, p.d, t.width(), t.height());
        const Signature s = {p.colour ? p.c.format : 0u, p.colour ? p.colours : 0u, p.depth};
        if (t.bind(kind, s, p.c.resource))
            o.postAt.push_back(static_cast<int>(i));
        if (t.phase() == Phase::Scene) {
            ++o.sceneItems;
            t.viewports_set(viewportsPerScenePass);
        }
        t.pass_drawn();
    }
    t.end_frame();
    o.matches = t.matches();
    o.mismatch = t.mismatch();
    return o;
}

// ---- The live log's replay (AC_PROBE_LOG) ----

uint32_t format_by_name(const std::string& name) {
    for (uint32_t f = 0; f < 130; ++f)
        if (format_name(f) == name)
            return f;
    return 0;
}

bool parse_target(const std::string& text, Target& t, uint32_t& colours) {
    unsigned w = 0, h = 0, samples = 0, more = 0;
    char fmt[64] = {};
    if (sscanf_s(text.c_str(), "%ux%u %63s x%u", &w, &h, fmt, static_cast<unsigned>(sizeof(fmt)), &samples) != 4)
        return false;
    t.width = w;
    t.height = h;
    t.format = format_by_name(fmt);
    t.samples = samples;
    t.resource = reinterpret_cast<const void*>(static_cast<uintptr_t>((w * 131 + h) * 64 + t.format));
    colours = 1;
    const size_t plus = text.find("(+");
    if (plus != std::string::npos && sscanf_s(text.c_str() + plus, "(+%u more)", &more) == 1)
        colours += more;
    return true;
}

void replay_log(const char* path) {
    std::ifstream in(path);
    if (!in) {
        std::printf("note AC_PROBE_LOG %s: not readable\n", path);
        return;
    }
    std::map<unsigned, Frame> frames;
    std::map<unsigned, std::vector<unsigned>> passNumbers;  // item -> pass number per frame
    uint32_t W = 0, H = 0;
    std::string line;
    while (std::getline(in, line)) {
        const size_t at = line.find("ac probe: frame ");
        if (at == std::string::npos)
            continue;
        unsigned frame = 0, pass = 0;
        const char* s = line.c_str() + at + 16;
        if (sscanf_s(s, "%u clear before pass %u", &frame, &pass) == 2 && line.find("MSAA depth") != std::string::npos) {
            const size_t d = line.find("depth ", line.find("MSAA depth"));
            Target t;
            uint32_t n = 0;
            if (parse_target(line.substr(d + 6), t, n)) {
                frames[frame].clear(t);
                passNumbers[frame].push_back(pass);
                W = t.width;
                H = t.height;
            }
            continue;
        }
        if (sscanf_s(s, "%u pass %u:", &frame, &pass) != 2)
            continue;
        const size_t ci = line.find(", colour "), di = line.find(", depth ", ci == std::string::npos ? 0 : ci);
        if (ci == std::string::npos || di == std::string::npos)
            continue;
        PassSpec p;
        const std::string colour = line.substr(ci + 9, di - ci - 9), depth = line.substr(di + 8);
        uint32_t colours = 1, dn = 0;
        p.colour = colour.rfind("none", 0) != 0 && parse_target(colour, p.c, colours);
        p.colours = p.colour ? colours : 0;
        p.depth = depth.rfind("none", 0) != 0 && parse_target(depth, p.d, dn);
        frames[frame].items.push_back({false, p});
        passNumbers[frame].push_back(pass);
    }
    if (frames.empty() || !W) {
        std::printf("note AC_PROBE_LOG: no described frames found\n");
        return;
    }
    Tracker t;
    t.set_size(W, H);
    for (const auto& [n, f] : frames)
        run(t, f);
    std::printf("note replay of %zu described frames at %ux%u: learned %s (post at %s; side passes:", frames.size(), W, H,
                t.learned() ? "yes" : "no", t.learned() ? signature_text(t.shape().post).c_str() : "-");
    for (const Signature& s : t.shape().sides)
        std::printf(" %s;", signature_text(s).c_str());
    std::printf(")\n");
    for (const auto& [n, f] : frames) {
        const Outcome o = run(t, f);
        std::printf("note frame %u:", n);
        for (size_t e = 0; e < o.postAt.size(); ++e) {
            // The eye's scene part: its depth clear's pass to the pass before its post.
            std::printf(" eye %zu's post starts at pass %u (its scene part ends at pass %u);", e,
                        passNumbers[n][static_cast<size_t>(o.postAt[e])], passNumbers[n][static_cast<size_t>(o.postAt[e])] - 1);
        }
        std::printf(" %s\n", o.matches ? "matches" : ("does not match: " + o.mismatch).c_str());
    }
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    char what[400];
    const uint32_t W = 5200, H = 4176;

    // ---- Learning, then applying ----
    {
        Tracker t;
        t.set_size(W, H);
        for (int i = 0; i < 2; ++i)
            run(t, live_frame(W, H, i == 1));
        check(!t.learned(), "two frames: still learning (uncut, no post told)");
        const Outcome third = run(t, live_frame(W, H));
        check(t.learned() && third.postAt.empty(), "the third frame of two eyes that agree: learned at its end");
        const LearnedShape& s = t.shape();
        std::snprintf(what, sizeof(what), "learned: the post at %s, the scene's own resolve %d; %zu side passes",
                      signature_text(s.post).c_str(), s.resolves(), s.sides.size());
        check(s.post == Signature{kR16, 1, false} && s.resolves() && s.is_side(Signature{kR11, 1, false}) &&
                  s.is_side(Signature{kR32, 1, false}) && !s.is_side(s.post),
              what);
        const Frame f = live_frame(W, H);
        const Outcome o = run(t, f);
        bool atResolve = o.postAt.size() == 2;
        for (int at : o.postAt)
            atResolve = atResolve && f.items[static_cast<size_t>(at)].second.c.format == kR16 &&
                        f.items[static_cast<size_t>(at)].second.c.width == W &&
                        !f.items[static_cast<size_t>(at - 1)].first &&
                        f.items[static_cast<size_t>(at - 1)].second.c.samples == 4;  // right after the last scene group
        check(atResolve && o.matches, "applied: each eye's post starts at its resolve, right after its last scene group");
        const Outcome once = run(t, live_frame(W, H, false));
        check(once.postAt.size() == 2 && once.matches, "a frame without the scene's second return: the same posts");
        // The phases at the right moments.
        Tracker u = t;
        u.begin_frame();
        u.depth_clear(tex(W, H, kD32, 4, 2));
        check(u.phase() == Phase::Scene && u.eye() == 0, "after the eye-size MSAA depth clear: eye 0's scene part");
        check(!u.bind(BindKind::FullFlat, {kR11, 1, false}, nullptr) && u.phase() == Phase::Scene &&
                  !u.bind(BindKind::FullFlat, {kR32, 1, false}, nullptr) && u.phase() == Phase::Scene,
              "a learned side pass (R11G11B10F, R32F): still the scene part");
        check(u.bind(BindKind::FullFlat, {kR16, 1, false}, nullptr) && u.phase() == Phase::Post,
              "the resolve's bind: the post");
        check(!u.depth_clear(tex(W, H, kD32, 1, 9)) && u.phase() == Phase::Post,
              "a non-MSAA depth clear isn't an eye start");
        u.depth_clear(tex(W, H, kD32, 4, 2));
        check(u.phase() == Phase::Scene && u.eye() == 1 && u.matches(), "the second clear: eye 1's scene part");
    }

    // ---- Frames that don't match ----
    {
        Tracker t;
        t.set_size(W, H);
        for (int i = 0; i < 3; ++i)
            run(t, live_frame(W, H));
        Frame back = live_frame(W, H);
        // The scene target again after eye 1's resolve.
        const Target scene = tex(W, H, kR16, 4, 1), depth = tex(W, H, kD32, 4, 2);
        back.items.insert(back.items.end() - 2, {false, PassSpec{true, scene, true, depth, 1}});
        const Outcome o = run(t, back);
        std::snprintf(what, sizeof(what), "the scene after the post: doesn't match (%s)", o.mismatch.c_str());
        check(!o.matches && o.mismatch.find("again after its post") != std::string::npos, what);
        Frame third = live_frame(W, H);
        third.clear(depth);
        third.pass(scene, &depth);
        const Outcome o3 = run(t, third);
        std::snprintf(what, sizeof(what), "a third eye span: doesn't match (%s)", o3.mismatch.c_str());
        check(!o3.matches && o3.mismatch == "a third eye span", what);
        // Single-pass stereo: one span, both eyes in it (two viewports at once).
        Frame single;
        single.clear(depth);
        single.pass(scene, &depth);
        single.pass(tex(W, H, kR16, 1, 40));
        single.pass(tex(W, H, kRGBA8, 1, 48));
        const Outcome os = run(t, single, 2);
        std::snprintf(what, sizeof(what), "single-pass stereo (one span, two viewports): doesn't match (%s)",
                      os.mismatch.c_str());
        check(!os.matches && os.mismatch.find("2 viewports at once") != std::string::npos, what);
        const Outcome o1 = run(t, single, 1);
        std::snprintf(what, sizeof(what), "one span (instanced stereo, one viewport): doesn't match at the frame's end (%s)",
                      o1.mismatch.c_str());
        check(!o1.matches && o1.mismatch.find("1 eye span, 1 with its post") != std::string::npos, what);
        const Outcome fine = run(t, live_frame(W, H));
        check(fine.matches && fine.postAt.size() == 2, "the next frame of the usual shape matches again");
        Frame none;
        none.pass(tex(3840, 2160, kRGBA8, 1, 3));
        const Outcome menu = run(t, none);
        check(menu.matches && !t.had_span(), "a frame without eye spans (a menu): nothing to match, no span");
    }

    // ---- Learning that can't succeed ----
    {
        Tracker t;
        t.set_size(W, H);
        Frame single;
        const Target scene = tex(W, H, kR16, 4, 1), depth = tex(W, H, kD32, 4, 2);
        single.clear(depth);
        single.pass(scene, &depth);
        single.pass(tex(W, H, kR16, 1, 40));
        for (uint32_t i = 0; i < Tracker::kLearnGiveUp && !t.learn_failed(); ++i)
            run(t, single);
        std::snprintf(what, sizeof(what), "single-span frames only: never learned, given up (%s)", t.learn_note().c_str());
        check(!t.learned() && t.learn_failed() && t.learn_note().find("not two") != std::string::npos, what);
        Tracker a;
        a.set_size(W, H);
        Frame ambiguous = live_frame(W, H);
        // The post's first pass (RGBA16F x1 full) also inside the scene, followed by the scene again.
        Frame f;
        for (auto& item : ambiguous.items) {
            f.items.push_back(item);
            if (!item.first && item.second.c.format == kR11 && item.second.c.width == W) {
                f.pass(tex(W, H, kR16, 1, 60));
                f.pass(scene, &depth);
            }
        }
        for (int i = 0; i < 6; ++i)
            run(a, f);
        std::snprintf(what, sizeof(what), "the post's first pass also a side pass: not learned (%s)", a.learn_note().c_str());
        check(!a.learned() && a.learn_note().find("also a side pass") != std::string::npos, what);
    }

    // ---- The cut's maths ----
    {
        const Rect eye = {0, 0, 2595, 2084};
        Rect r;
        int level = -1;
        check(cut_rect(0, 0, W, H, W, H, W, H, eye, true, r, level) == CutResult::Full && r.w == 2595 && r.h == 2084 &&
                  r.x == 0 && level == 0,
              "a viewport over the whole image: the eye's rect");
        check(cut_rect(0, 0, W, H, W / 2, H / 2, W, H, eye, true, r, level) == CutResult::Kept,
              "the whole image's size on a smaller target: kept");
        check(cut_rect(0, 0, W / 2, H / 2, W / 2, H / 2, W, H, eye, true, r, level) == CutResult::Mip && level == 1 &&
                  r.w == 1297 && r.h == 1042,
              "the half-size level (floor, as the mid-scene chain): the eye's rect halved, floored");
        check(cut_rect(0, 0, W / 2, H / 2, W / 2, H / 2, W, H, eye, false, r, level) == CutResult::Kept,
              "with ac_cut_mips off: the half-size level kept");
        bool cx = false, cy = false;
        check(mip_level(2595, 2084, 5190, 4168, cx, cy) == 1 && mip_level(1297, 1042, 5190, 4168, cx, cy) == 2 && !cx &&
                  !cy && mip_level(1298, 1042, 5190, 4168, cx, cy) == 2 && cx && !cy &&
                  mip_level(648, 521, 5190, 4168, cx, cy) == 3 && mip_level(2, 2, 5190, 4168, cx, cy) == 11,
              "mip levels of 5190x4168 (the live log's chain: 2595x2084, 1297x1042 floor, 1298x1042 ceil, 648x521, 2x2)");
        check(mip_level(3633, 2918, 5190, 4168, cx, cy) == 0 && mip_level(32, 32, 5190, 4168, cx, cy) == 0 &&
                  mip_level(5190, 4168, 5190, 4168, cx, cy) == 0,
              "not mip levels: 3633x2918 (70%), 32x32, the full size");
        const Rect h1 = scale_rect({0, 0, 1297, 1043}, 1, true, false);
        check(h1.w == 649 && h1.h == 521, "a level's rect rounds each axis as the target did");
        check(scale_rect(eye, 11, false, false).w == 1 && scale_rect(eye, 11, false, false).h == 1,
              "the 2x2 level: at least a pixel");
        check(cut_rect(1, 0, W, H, W, H, W, H, eye, true, r, level) == CutResult::Kept &&
                  cut_rect(0, 0, W - 1, H, W, H, W, H, eye, true, r, level) == CutResult::Kept &&
                  cut_rect(0, 0, 3633, 2918, 3633, 2918, W, H, eye, true, r, level) == CutResult::Kept,
              "anything else kept as it is");
        SizeCounts kept;
        for (uint32_t i = 0; i < 20; ++i)
            kept.add(32 + i, 32);
        kept.add(32, 32);
        check(kept.total == 21 && kept.sizes.size() == SizeCounts::kNamed && kept.others == 8 &&
                  kept.text().find("32x32 (2)") == 0,
              "the kept sizes counted, the first 12 named");
    }

    // ---- The eyes' rects as the layer lays them out (views4_rect_beside: view_rect_in_image's maths) ----
    {
        struct Case {
            double outer, focus;
            int imageW, imageH;
        } const cases[] = {{0.5, 0.35, 5200, 4176}, {0.5, 0.5, 5200, 4176}, {0.6, 0.35, 6236, 5008}, {0.4, 0.3, 4160, 3340}};
        for (const Case& c : cases) {
            simqvfr::Views4Layout l = simqvfr::views4_layout(c.outer, c.focus, c.focus);
            l.secondViewRoom = l.secondViewBeside = true;
            simqvfr::ViewRect r0, r1;
            const bool ok = simqvfr::views4_rect_beside(l, 0, c.imageW, c.imageH, r0) &&
                            simqvfr::views4_rect_beside(l, 1, c.imageW, c.imageH, r1);
            const double expectW = c.imageW / l.beside_scale(), expectH = c.imageH / l.beside_scale();
            std::snprintf(what, sizeof(what),
                          "periphery %.0f%%, focus %.0f%%: image %dx%d (beside_scale %.4f), eyes %dx%d and %dx%d at the "
                          "top-left",
                          c.outer * 100, c.focus * 100, c.imageW, c.imageH, l.beside_scale(), r0.width, r0.height, r1.width,
                          r1.height);
            check(ok && r0.left == 0 && r0.top == 0 && r1.left == 0 && r1.top == 0 && r0.width == r1.width &&
                      r0.height == r1.height && std::abs(r0.width - expectW) <= 1 && std::abs(r0.height - expectH) <= 1,
                  what);
        }
    }

    // ---- The A/B, the eyes, the settings ----
    {
        int uncut = 0, before = 0;
        for (uint64_t n = 0; n < 899; ++n) {
            uncut += uncut_frame(n, 90) ? 1 : 0;
            before += before_uncut(n, 90) && uncut_frame(n + 1, 90) ? 1 : 0;
        }
        check(uncut == 9 && before == 9 && !uncut_frame(0, 90) && uncut_frame(90, 90) && before_uncut(89, 90) &&
                  !uncut_frame(5, 0) && !before_uncut(5, 0),
              "every 90th frame uncut (not the first), each after a cut one; 0: never");
        check(left_span(+0.06f, -0.06f, -1.1, 0.9) == 0 && left_span(-0.06f, +0.06f, -1.1, 0.9) == 1 &&
                  left_span(0.06f, 0.06f, -1.1, 0.9) == -1 && left_span(0.06f, -0.06f, -1.0, 1.0) == -1,
              "the left eye's span by the off-axis term's sign (DirectX's off-centre projection)");
        const CutSettings d = cut_settings(-1, -1, -1, -1);
        check(d.cut && d.mips && d.every == 90 && d.samples == 8, "unset: cut, mips cut, an uncut frame every 90, 8 pairs");
        const CutSettings o = cut_settings(0, 0, 0, 0);
        const CutSettings big = cut_settings(1, 1, 99999999, 99999);
        check(!o.cut && !o.mips && o.every == 0 && o.samples == 1 && big.every == CutSettings::kMaxEvery &&
                  big.samples == CutSettings::kMaxSamples,
              "set: as given, clamped");
    }

    char* log = nullptr;
    size_t logLength = 0;
    if (_dupenv_s(&log, &logLength, "AC_PROBE_LOG") == 0 && log) {
        replay_log(log);
        std::free(log);
    }
    return test_result();
}
