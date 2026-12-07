// Assetto Corsa's mod, the cut's pure parts (src/games/ac/mod_cut_logic.h): the live eye tracker v2 (the shape from the
// frames before) on frames shaped as the live game's (session-20261206-115644: the depth-only pass, R11G11B10F and R32F
// side passes, the downsample chain, the scene's returns; and as session-20261206-174013 showed, 5 groups when driving
// with a mid-scene R16G16B16A16F x1 pass like the post's first): steady 3 and 5 groups, the switches 3 -> 5 and 5 -> 3,
// an eye a group short, three spans, one span, two viewports, the off switch's run; the cut's maths
// (whole-image and mip-level viewports, what is kept), the eyes' rects for a few image sizes as the layer lays them out,
// the A/B schedule, which span is which eye, the settings. With AC_PROBE_LOG set to a probe log, its described frames are
// replayed through the tracker and each eye's post start printed (a local check, not part of the suite's verdict).
#include <algorithm>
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

// The live game's frame at the image size W x H: the frame's head (shadows, cube maps: other sizes), two eyes with `ga`
// and `gb` scene groups (3: as right after loading; 5: as when driving, the 4th after a mid-scene full-size
// R16G16B16A16_FLOAT x1 pass, the same signature as the post's first), the mirror's tail. `final8`: the post has its
// eye-size 8-bit passes (the hard stop).
Frame live_frame(uint32_t W, uint32_t H, uint32_t ga = 3, uint32_t gb = 3, bool final8 = true) {
    Frame f;
    const Target scene = tex(W, H, kR16, 4, 1), depth = tex(W, H, kD32, 4, 2);
    f.pass(tex(3840, 2160, kRGBA8, 1, 3));
    f.depth_only(tex(4096, 4096, kD32, 1, 4));
    f.pass(tex(512, 512, kR16, 1, 5), &depth);  // (another size: not a scene group)
    for (int eye = 0; eye < 2; ++eye) {
        const uint32_t groups = eye == 0 ? ga : gb;
        f.clear(depth);
        f.pass(scene, &depth);  // group 1
        f.depth_only(depth);
        f.pass(tex(W, H, kR11, 1, 10));
        for (uint32_t k = 1, w = W / 2, h = H / 2; w >= 1 && h >= 1 && k < 12; ++k, w /= 2, h /= 2)
            f.pass(tex(w, h, kR11, 1, 20 + static_cast<int>(k)));
        if (groups >= 2) {
            f.pass(tex(W, H, kR32, 1, 11));
            f.pass(scene, &depth);  // group 2
        }
        if (groups >= 3) {
            f.pass(tex(W * 7 / 10, H * 7 / 10, kR32, 1, 12));
            f.pass(tex(32, 32, kR16, 1, 13));
            f.pass(scene, &depth);  // group 3
        }
        for (uint32_t g = 4; g <= groups; ++g) {
            f.pass(tex(W, H, kR16, 1, 40));  // the mid-scene copy: the post's first pass's signature (and target)
            f.pass(scene, &depth);           // group g
        }
        // The post: the game's resolve, then ~a dozen passes at the full, half and smaller sizes, ending 8-bit.
        f.pass(tex(W, H, kR16, 1, 40));
        f.pass(tex(W, H, kR32, 1, 41));
        f.pass(tex(W, H, kR16, 1, 42));
        f.pass(tex((W + 1) / 2, (H + 1) / 2, kR16, 1, 43));
        f.pass(tex((W + 1) / 2, (H + 1) / 2, kR11, 1, 44));
        f.pass(tex(128, 103, kRGBA8, 1, 45));
        f.pass(tex(W, H, final8 ? kRGBA8 : kR11, 1, 46));
        f.pass(tex(W, H, kR16, 1, 47));
        f.pass(tex(W, H, final8 ? kRGBA8 : kR16, 1, 48 + eye));
    }
    f.pass(tex(3840, 2160, kRGBA8, 1, 3));
    return f;
}

struct Run {
    std::vector<int> postAt;    // the item indices where a post was declared
    std::vector<int> resumeAt;  // where the scene came back after one
    std::vector<int> cutItems;  // items bound in a scene part (what the cut would cut)
    FrameResult r;
};

Run run(Tracker& t, const Frame& f, uint32_t viewportsPerScenePass = 1) {
    Run o;
    t.begin_frame();
    for (size_t i = 0; i < f.items.size(); ++i) {
        const PassSpec& p = f.items[i].second;
        if (f.items[i].first) {
            t.depth_clear(p.d);
            continue;
        }
        const BindKind kind = bind_kind(p.colour, p.c, p.depth, p.d, t.width(), t.height());
        const Signature s = {p.colour ? p.c.format : 0u, p.colour ? p.colours : 0u, p.depth};
        const BindEvent e = t.bind(kind, s);
        if (e == BindEvent::Post)
            o.postAt.push_back(static_cast<int>(i));
        else if (e == BindEvent::Resume)
            o.resumeAt.push_back(static_cast<int>(i));
        if (t.phase() == Phase::Scene) {
            o.cutItems.push_back(static_cast<int>(i));
            t.viewports_set(viewportsPerScenePass);
        }
        t.pass_drawn();
    }
    t.end_frame();
    o.r = t.last();
    return o;
}

// The item index of each eye's last scene group (the eye's span: from its clear to the next).
std::vector<int> last_groups(const Frame& f, uint32_t W, uint32_t H) {
    std::vector<int> last;
    for (size_t i = 0; i < f.items.size(); ++i) {
        if (f.items[i].first) {
            last.push_back(-1);
            continue;
        }
        const PassSpec& p = f.items[i].second;
        if (!last.empty() && bind_kind(p.colour, p.c, p.depth, p.d, W, H) == BindKind::Scene)
            last.back() = static_cast<int>(i);
    }
    return last;
}

std::string outcomes(const FrameResult& r) {
    std::string s;
    for (uint32_t e = 0; e < r.kept(); ++e)
        s += printf_string("%s%s (%u groups, %u expected, %u resumes)", e ? ", " : "", outcome_name(r.run[e].outcome),
                           r.run[e].groups, r.run[e].expected, r.run[e].resumes);
    return s;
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
    for (int round = 0; round < 2; ++round)
        for (const auto& [n, f] : frames) {
            const Run o = run(t, f);
            if (round == 0)
                continue;
            std::printf("note frame %u: %s; ready %d;", n, t.shape_text().c_str(), o.r.ready ? 1 : 0);
            for (int at : o.postAt)
                std::printf(" post declared at pass %u;", passNumbers[n][static_cast<size_t>(at)]);
            for (int at : o.resumeAt)
                std::printf(" the scene back at pass %u;", passNumbers[n][static_cast<size_t>(at)]);
            std::printf(" eyes: %s\n", outcomes(o.r).c_str());
        }
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    char what[400];
    const uint32_t W = 5200, H = 4176;

    // ---- Start-up, then a steady shape of 3 groups ----
    {
        Tracker t;
        t.set_size(W, H);
        const Run first = run(t, live_frame(W, H));
        check(!first.r.ready && first.postAt.size() == 2 && first.r.run[0].outcome == Outcome::Unknown &&
                  first.r.run[0].hardStop && first.r.run[0].groups == 3 && first.r.run[1].groups == 3,
              "the first frame: not cut, no G yet (the post declared at the hard stop only), 3 groups counted per eye");
        const Run second = run(t, live_frame(W, H));
        check(!second.r.ready && second.r.sameShape && t.shape_text() == "eyes 2, scene groups 3/3, post after group 3/3",
              ("the second frame agrees: cutting from the next (" + t.shape_text() + ")").c_str());
        const Frame f = live_frame(W, H);
        const Run o = run(t, f);
        const std::vector<int> last = last_groups(f, W, H);
        std::snprintf(what, sizeof(what), "steady 3: each eye's post declared at the bind right after its 3rd group, exact "
                                          "(%s)",
                      outcomes(o.r).c_str());
        check(o.r.ready && o.postAt.size() == 2 && last.size() == 2 && o.postAt[0] == last[0] + 1 &&
                  o.postAt[1] == last[1] + 1 && o.resumeAt.empty() && o.r.run[0].outcome == Outcome::Exact &&
                  o.r.run[1].outcome == Outcome::Exact && !o.r.wrong && t.wrong_run() == 0,
              what);
        check(o.r.run[0].afterLast == Signature{kR16, 1, false} && !o.r.run[0].afterLastChanged,
              "the post's first pass: R16G16B16A16_FLOAT x1, as the frame before's (the cross-check)");
        // The phases at the right moments.
        Tracker u = t;
        u.begin_frame();
        u.depth_clear(tex(W, H, kD32, 4, 2));
        check(u.phase() == Phase::Scene && u.eye() == 0 && u.expected(0) == 3, "after the eye-size MSAA depth clear: eye 0's "
                                                                                 "scene part, G 3");
        u.bind(BindKind::Scene, {kR16, 1, true});
        u.pass_drawn();
        check(u.bind(BindKind::FullFlat, {kR16, 1, false}) == BindEvent::None && u.phase() == Phase::Scene,
              "an eye-size R16G16B16A16F x1 pass after group 1 of 3: still the scene part (a side pass)");
        check(!u.depth_clear(tex(W, H, kD32, 1, 9)) && u.phase() == Phase::Scene, "a non-MSAA depth clear isn't an eye start");
        check(u.bind(BindKind::Final8, {kRGBA8, 1, false}) == BindEvent::Post && u.phase() == Phase::Post,
              "the eye-size 8-bit bind: the hard stop, the post whatever the count");
        check(u.bind(BindKind::SceneLike, {0, 0, true}) == BindEvent::Resume && u.phase() == Phase::Scene,
              "the eye's MSAA depth bound again after the post: the scene part again");
        u.depth_clear(tex(W, H, kD32, 4, 2));
        check(u.phase() == Phase::Scene && u.eye() == 1 && u.run(0)->outcome == Outcome::Late && u.run(0)->endedInScene,
              "the second clear: eye 1's scene part; eye 0 ended in its scene part: late");
    }

    // ---- Steady 5 groups: the mid-scene R16G16B16A16F x1 pass isn't the post ----
    {
        Tracker t;
        t.set_size(W, H);
        run(t, live_frame(W, H, 5, 5));
        run(t, live_frame(W, H, 5, 5));
        const Frame f = live_frame(W, H, 5, 5);
        const Run o = run(t, f);
        const std::vector<int> last = last_groups(f, W, H);
        bool midCut = o.postAt.size() == 2;  // every mid-scene R16 pass bound in the scene part (cut)
        for (size_t i = 0; midCut && i < f.items.size(); ++i)
            if (!f.items[i].first && f.items[i].second.c.resource == tex(W, H, kR16, 1, 40).resource &&
                (last[0] > static_cast<int>(i) || (last[1] > static_cast<int>(i) && o.postAt[0] < static_cast<int>(i))))
                midCut = midCut && std::find(o.cutItems.begin(), o.cutItems.end(), static_cast<int>(i)) != o.cutItems.end();
        std::snprintf(what, sizeof(what), "steady 5: the post after the 5th group, the mid-scene copies cut with the scene, "
                                          "no resume (%s; %s)",
                      t.shape_text().c_str(), outcomes(o.r).c_str());
        check(o.postAt.size() == 2 && o.postAt[0] == last[0] + 1 && o.postAt[1] == last[1] + 1 && o.resumeAt.empty() &&
                  midCut && o.r.run[0].outcome == Outcome::Exact && o.r.run[1].outcome == Outcome::Exact &&
                  t.shape_text() == "eyes 2, scene groups 5/5, post after group 5/5",
              what);
    }

    // ---- 3 -> 5: early on the switch frame and until the 3s leave the window; never counted ----
    {
        Tracker t;
        t.set_size(W, H);
        for (int i = 0; i < 3; ++i)
            run(t, live_frame(W, H));
        const Frame f = live_frame(W, H, 5, 5);
        const Run o = run(t, f);
        const std::vector<int> last = last_groups(f, W, H);
        std::snprintf(what, sizeof(what), "the 3 -> 5 frame: the post declared after group 3 (at the mid-scene copy), the "
                                          "scene back twice per eye, cut again, the post again after group 5: early, not "
                                          "counted (%s; posts %zu, resumes %zu)",
                      outcomes(o.r).c_str(), o.postAt.size(), o.resumeAt.size());
        check(o.postAt.size() == 6 && o.resumeAt.size() == 4 && o.postAt[2] == last[0] + 1 && o.postAt[5] == last[1] + 1 &&
                  o.r.run[0].outcome == Outcome::Early && o.r.run[0].resumes == 2 && o.r.run[0].declaredAfter == 3 &&
                  o.r.run[0].groups == 5 && o.r.shapeChanged && !o.r.ruleWrong && t.wrong_run() == 0,
              what);
        // The scene groups after the early declaration are cut again (bound in the scene part).
        check(std::find(o.cutItems.begin(), o.cutItems.end(), last[0]) != o.cutItems.end() &&
                  std::find(o.cutItems.begin(), o.cutItems.end(), last[1]) != o.cutItems.end(),
              "the 3 -> 5 frame: its 4th and 5th groups cut (the passes between them uncut)");
        const Run next = run(t, live_frame(W, H, 5, 5));
        check(next.r.run[0].outcome == Outcome::Early && next.r.run[0].expected == 3 && next.r.sameShape &&
                  !next.r.ruleWrong && t.wrong_run() == 0,
              "the frame after: G still 3 (the window's smallest): early again, the shape held but G wasn't its count: "
              "not counted");
        for (uint32_t i = 0; i < Tracker::kWindow; ++i)
            run(t, live_frame(W, H, 5, 5));
        const Run settled = run(t, live_frame(W, H, 5, 5));
        check(settled.r.run[0].outcome == Outcome::Exact && settled.r.run[1].outcome == Outcome::Exact &&
                  settled.r.run[0].expected == 5 && settled.resumeAt.empty() && t.wrong_run() == 0,
              "once the 3s left the window: G 5, exact");
    }

    // ---- 5 -> 3: late on the switch frame (the hard stop), exact on the next ----
    {
        Tracker t;
        t.set_size(W, H);
        for (int i = 0; i < 3; ++i)
            run(t, live_frame(W, H, 5, 5));
        const Frame f = live_frame(W, H, 3, 3);
        const Run o = run(t, f);
        const std::vector<int> last = last_groups(f, W, H);
        // The post's passes up to its first eye-size 8-bit pass (item 46's) stay in the scene part.
        int hardStop = -1;
        for (size_t i = static_cast<size_t>(last[0]); i < f.items.size(); ++i)
            if (!f.items[i].first && f.items[i].second.c.format == kRGBA8 && f.items[i].second.c.width == W) {
                hardStop = static_cast<int>(i);
                break;
            }
        std::snprintf(what, sizeof(what), "the 5 -> 3 frame: the post declared at the hard stop (the first eye-size 8-bit "
                                          "bind), late, not counted (%s)",
                      outcomes(o.r).c_str());
        check(o.postAt.size() == 2 && o.postAt[0] == hardStop && o.r.run[0].outcome == Outcome::Late &&
                  o.r.run[0].hardStop && o.r.run[1].outcome == Outcome::Late && !o.r.ruleWrong && t.wrong_run() == 0,
              what);
        const Run next = run(t, live_frame(W, H, 3, 3));
        check(next.postAt.size() == 2 && next.postAt[0] == last_groups(live_frame(W, H, 3, 3), W, H)[0] + 1 &&
                  next.r.run[0].outcome == Outcome::Exact && next.r.run[0].expected == 3,
              "the frame after: G 3 (the window's smallest), exact");
    }

    // ---- An eye with a group fewer than expected; a post without an 8-bit pass ----
    {
        Tracker t;
        t.set_size(W, H);
        for (int i = 0; i < 3; ++i)
            run(t, live_frame(W, H, 5, 5));
        const Run o = run(t, live_frame(W, H, 5, 4));
        check(o.r.run[0].outcome == Outcome::Exact && o.r.run[1].outcome == Outcome::Late && o.r.run[1].hardStop &&
                  o.r.run[1].groups == 4,
              "eye 1 with 4 groups of 5: late (the hard stop), eye 0 exact");
        Tracker u;
        u.set_size(W, H);
        for (int i = 0; i < 3; ++i)
            run(u, live_frame(W, H, 5, 5));
        const Frame f = live_frame(W, H, 4, 4, false);
        const Run n = run(u, f);
        // Eye 0's span ends at eye 1's clear: nothing after it is eye 0's scene part.
        size_t clear1 = 0;
        for (size_t i = 0, c = 0; i < f.items.size(); ++i)
            if (f.items[i].first && ++c == 2)
                clear1 = i;
        std::snprintf(what, sizeof(what), "4 of 5 groups and no eye-size 8-bit pass: each eye ends in its scene part "
                                          "(late), the next eye's clear and the frame's end close it (%s)",
                      outcomes(n.r).c_str());
        check(n.postAt.empty() && n.r.run[0].outcome == Outcome::Late && n.r.run[0].endedInScene &&
                  n.r.run[1].outcome == Outcome::Late && clear1 > 0,
              what);
    }

    // ---- Three spans, one span, two viewports: the shape's start-up again, and the off switch ----
    {
        Tracker t;
        t.set_size(W, H);
        for (int i = 0; i < 3; ++i)
            run(t, live_frame(W, H));
        const Target scene = tex(W, H, kR16, 4, 1), depth = tex(W, H, kD32, 4, 2);
        Frame third = live_frame(W, H);
        third.clear(depth);
        third.pass(scene, &depth);
        const Run o3 = run(t, third);
        check(o3.r.eyes == 3 && o3.r.wrong && !o3.r.ruleWrong && t.wrong_run() == 0,
              "a third eye span: wrong, a shape change (not counted)");
        const Run after = run(t, live_frame(W, H));
        check(!after.r.ready, "the frame after three spans: not cut (the shape must agree twice again)");
        const Run again = run(t, live_frame(W, H));
        check(!again.r.ready && run(t, live_frame(W, H)).r.ready, "two agreeing frames: cut again from the next");

        Frame single;
        single.clear(depth);
        single.pass(scene, &depth);
        single.pass(tex(W, H, kR16, 1, 40));
        single.pass(tex(W, H, kRGBA8, 1, 48));
        uint32_t frames = 0;
        while (t.wrong_run() < Tracker::kOffAfter && frames < 100) {
            run(t, single);
            ++frames;
        }
        std::snprintf(what, sizeof(what), "one span a frame (single-pass stereo): the run reaches %u after %u frames (the "
                                          "first a shape change)",
                      Tracker::kOffAfter, frames);
        check(frames == Tracker::kOffAfter + 1 && t.shape_text().find("eyes 1") == 0, what);
        Tracker v;
        v.set_size(W, H);
        frames = 0;
        while (v.wrong_run() < Tracker::kOffAfter && frames < 100) {
            const Run o = run(v, live_frame(W, H), 2);
            check(frames > 0 || (o.r.broken && o.r.brokenWhy.find("2 viewports at once") != std::string::npos),
                  "two viewports at once in a scene part: the frame is broken");
            ++frames;
        }
        check(frames == Tracker::kOffAfter + 1 && !run(v, live_frame(W, H)).r.ready,
              "two viewports every frame: the run reaches the off switch; never ready");
        Frame none;
        none.pass(tex(3840, 2160, kRGBA8, 1, 3));
        for (int i = 0; i < 3; ++i)
            run(v, live_frame(W, H), 2);
        const uint32_t before = v.wrong_run();
        const Run menu = run(v, none);
        check(!menu.r.hadSpan && !menu.r.wrong && before >= 3 && v.wrong_run() == before,
              "a frame without eye spans (a menu): nothing to judge, the run as it was");
    }

    // ---- The streak: shape changes don't count, a stable wrong rule does ----
    {
        Tracker t;
        t.set_size(W, H);
        for (int i = 0; i < 2; ++i)
            run(t, live_frame(W, H));
        uint32_t most = 0;
        for (int i = 0; i < 200; ++i) {
            run(t, live_frame(W, H, i % 2 ? 3 : 5, i % 2 ? 3 : 5));
            most = std::max(most, t.wrong_run());
        }
        std::snprintf(what, sizeof(what), "3 and 5 groups alternating for 200 frames: the 5s early, never counted (the "
                                          "longest run %u); still cutting (%d)",
                      most, t.last().ready ? 1 : 0);
        check(most == 0 && t.last().ready, what);
        // A stable shape the rule gets wrong: the post binds the eye's MSAA depth again after its first pass (a resume
        // with no new group), every frame.
        Frame odd = live_frame(W, H);
        const Target depth = tex(W, H, kD32, 4, 2);
        for (size_t i = 0; i < odd.items.size(); ++i)
            if (!odd.items[i].first && odd.items[i].second.c.resource == tex(W, H, kR32, 1, 41).resource) {
                PassSpec p;
                p.colour = false;
                p.depth = true;
                p.d = depth;
                odd.items.insert(odd.items.begin() + static_cast<long>(i), {false, p});
                ++i;
            }
        Tracker u;
        u.set_size(W, H);
        uint32_t frames = 0;
        while (u.wrong_run() < Tracker::kOffAfter && frames < 100) {
            run(u, odd);
            ++frames;
        }
        std::snprintf(what, sizeof(what), "a stable shape the rule gets wrong (the scene back after every post, the count "
                                          "right): the run reaches %u after %u frames (%s)",
                      Tracker::kOffAfter, frames, outcomes(u.last()).c_str());
        check(frames >= Tracker::kOffAfter && frames <= Tracker::kOffAfter + 2 && u.last().ruleWrong &&
                  u.last().run[0].outcome == Outcome::Early,
              what);
        Tracker n;
        n.set_size(W, H);
        uint32_t k = 0;
        Frame single;
        single.clear(depth);
        single.pass(tex(W, H, kR16, 4, 1), &depth);
        while (n.unsettled() < Tracker::kSettleGiveUp && k < 2000) {
            run(n, k % 2 ? single : live_frame(W, H));
            ++k;
        }
        check(n.unsettled() >= Tracker::kSettleGiveUp && k == Tracker::kSettleGiveUp,
              "a shape that never agrees twice: the give-up count reached after 600 frames with spans");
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
