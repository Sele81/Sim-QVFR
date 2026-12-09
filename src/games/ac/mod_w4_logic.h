// Assetto Corsa's mod: W4's pure parts, no Direct3D (the tests run them alone). Built with the SDK alone.
//
// W4 (`ac_w4`, on top of W3): the focus picture made by the game's OWN post-processing, replayed on the focus view,
// instead of W2/W3's colour transfer. Measured first (sim-qvfr-local\ac\reports\w4-post-chain.md): each eye's post is
// a chain of per-pixel passes (the tone-weighted MSAA resolve, Custom Shaders Patch's brightness and sRGB encode,
// YEBIS's input copy, YEBIS's tone pass, the final fade) plus ONE low-frequency layer (YEBIS's glare, at half the eye's
// size, screen-blended in the tone pass), a vignette (a function of the eye position) and an ordered dither. The HUD and
// the apps are a quad drawn in the scene (already in the focus view). A per-channel curve can't follow the glare (it
// varies across the box) nor the tone pass's saturation matrix (it mixes the channels): the transfer's error is spatial,
// and largest at a bright/dark boundary, where the box's edge then shows a seam (the W3 run's frame 1575).
//
// So W4 runs the game's own pixel shaders again for each eye's focus view, in the eye's post, each with the constants it
// had at the eye's draw (snapshotted), its samplers and its other inputs: the resolve's pixel-position twin over the
// room (the game's own weighting), the brightness pass, the YEBIS input pass and the tone pass on the focus picture, and
// after the eye's final, the final pass (its fades). The tone pass reads the EYE's glare, exposure and dither where the
// eye reads them for each focus pixel: its interpolants measured by a 2x2 probe draw of the game's own vertex shader and
// vertices (they are affine in the screen), the scene input's own interpolant pointed at the focus picture. So everything
// per pixel is the game's by construction, and the glare is the eye's own: at the box's edge the focus picture and the
// periphery read the same glare at the same place. Each pass is recognised by its pixel shader's identity (the service's
// hash) and each pass's input checked to be the output of the one before; a chain that doesn't match (another Custom
// Shaders Patch or YEBIS configuration, a pass missing) leaves that eye to W3's transfer for the frame, said once a reason.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "mod_probe_logic.h"
#include "mod_w3_logic.h"

namespace acmod {

// ---- Settings ----

struct W4Settings {
    bool on = false;      // ac_w4 (settings.json default 0): the focus picture by the game's own post, replayed
    std::string shaders;  // ac_w4_shaders (ini only, a developer's): the passes' pixel shaders by role, replacing the
                          // game's known ones ("resolve=<16 hex>,tone=<16 hex>,..."; empty: the game's)
};

inline W4Settings w4_settings(int on, const std::string& shaders = std::string()) {
    W4Settings s;
    if (on >= 0)
        s.on = on != 0;
    s.shaders = shaders;
    return s;
}

// ---- The passes ----

enum class W4Role : int { Resolve = 0, Brightness = 1, Input = 2, Tone = 3, Final = 4, Count = 5 };
inline constexpr int kW4Roles = static_cast<int>(W4Role::Count);

inline const char* w4_role_name(W4Role r) {
    switch (r) {
        case W4Role::Resolve: return "resolve";
        case W4Role::Brightness: return "brightness";
        case W4Role::Input: return "input";
        case W4Role::Tone: return "tone";
        case W4Role::Final: return "final";
        default: return "?";
    }
}

// What W4's own vertex shader gives each pass's pixel shader (its input signature, as the game's vertex shader made
// it): kPosUv: SV_Position then one TEXCOORD (the resolve, the brightness pass); kTex: TEXCOORD0..n-1 then SV_Position.
enum class W4Layout : int { PosUv = 0, Tex = 1 };

// A role's facts (the capture's: report w4-post-chain.md): the layout, how many TEXCOORDs its vertex shader writes, the
// interpolant its scene input is sampled at (the focus picture's UV there), whether the others are the eye's (measured
// by the probe: the tone pass's glare, vignette, exposure and dither, the final's fades), and whether its input is the
// eye's multisampled scene colour (the resolve, replayed by its pixel-position twin).
struct W4RoleFacts {
    W4Layout layout = W4Layout::Tex;
    uint32_t texcoords = 1;
    int sceneTexcoord = 0;
    bool probe = false;
    bool msInput = false;
    bool required = false;  // the chain needs it (the resolve, the tone pass, the final)
};

inline W4RoleFacts w4_role_facts(W4Role r) {
    W4RoleFacts f;
    switch (r) {
        case W4Role::Resolve: f.layout = W4Layout::PosUv; f.msInput = true; f.required = true; break;
        case W4Role::Brightness: f.layout = W4Layout::PosUv; break;
        case W4Role::Input: f.layout = W4Layout::Tex; f.texcoords = 1; break;
        case W4Role::Tone: f.layout = W4Layout::Tex; f.texcoords = 5; f.probe = true; f.required = true; break;
        case W4Role::Final: f.layout = W4Layout::Tex; f.texcoords = 4; f.probe = true; f.required = true; break;
        default: break;
    }
    return f;
}

struct W4Shader {
    W4Role role = W4Role::Count;
    uint64_t hash = 0;
};

// A shader's hash from the service's name of it (16 hex digits: the checksum's first two words in order; the inverse of
// sqvfr::multi_view_shader_name). False: not 16 hex digits.
inline bool w4_hash_of(const std::string& name, uint64_t& out) {
    if (name.size() != 16)
        return false;
    uint32_t words[2] = {};
    for (int w = 0; w < 2; ++w)
        for (int i = 0; i < 8; ++i) {
            const char c = name[static_cast<size_t>(w * 8 + i)];
            uint32_t d;
            if (c >= '0' && c <= '9')
                d = static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f')
                d = static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                d = static_cast<uint32_t>(c - 'A' + 10);
            else
                return false;
            words[w] = (words[w] << 4) | d;
        }
    out = static_cast<uint64_t>(words[0]) | (static_cast<uint64_t>(words[1]) << 32);
    return true;
}

inline std::string w4_name_of(uint64_t hash) {
    return printf_string("%08x%08x", static_cast<unsigned>(hash & 0xffffffffu), static_cast<unsigned>(hash >> 32));
}

// Assetto Corsa's (with Custom Shaders Patch 0.2.11, YEBIS as the game ships it), from the capture and the dumps.
inline std::vector<W4Shader> w4_default_shaders() {
    const struct {
        W4Role role;
        const char* name;
    } k[] = {{W4Role::Resolve, "2852c53ef0bde843"},
             {W4Role::Brightness, "1e3ccbec12f04e48"},
             {W4Role::Input, "6835a665526c1107"},
             {W4Role::Tone, "3f4044ecdbbfb7c2"},
             {W4Role::Final, "69a854fd76c830eb"}};
    std::vector<W4Shader> v;
    for (const auto& e : k) {
        uint64_t h = 0;
        if (w4_hash_of(e.name, h))
            v.push_back({e.role, h});
    }
    return v;
}

// ac_w4_shaders: "role=<16 hex>" entries, comma separated; a role named replaces the game's for it (it may be named
// more than once: variants). False (with why): an entry that isn't one; the table then stays the game's.
inline bool w4_parse_shaders(const std::string& text, std::vector<W4Shader>& table, std::string* why = nullptr) {
    std::vector<W4Shader> given;
    size_t at = 0;
    while (at <= text.size()) {
        size_t end = text.find(',', at);
        if (end == std::string::npos)
            end = text.size();
        std::string item = text.substr(at, end - at);
        item.erase(std::remove(item.begin(), item.end(), ' '), item.end());
        at = end + 1;
        if (item.empty())
            continue;
        const size_t eq = item.find('=');
        W4Role role = W4Role::Count;
        if (eq != std::string::npos)
            for (int r = 0; r < kW4Roles; ++r)
                if (item.compare(0, eq, w4_role_name(static_cast<W4Role>(r))) == 0 &&
                    eq == std::strlen(w4_role_name(static_cast<W4Role>(r))))
                    role = static_cast<W4Role>(r);
        uint64_t h = 0;
        if (role == W4Role::Count || !w4_hash_of(item.substr(eq + 1), h)) {
            if (why)
                *why = "not role=<16 hex digits>: \"" + item + "\"";
            return false;
        }
        given.push_back({role, h});
    }
    if (given.empty())
        return true;
    std::vector<W4Shader> out;
    for (const W4Shader& s : table) {
        bool replaced = false;
        for (const W4Shader& g : given)
            replaced = replaced || g.role == s.role;
        if (!replaced)
            out.push_back(s);
    }
    out.insert(out.end(), given.begin(), given.end());
    table = out;
    return true;
}

inline int w4_role_of(const std::vector<W4Shader>& table, uint64_t hash) {
    for (const W4Shader& s : table)
        if (s.hash == hash)
            return static_cast<int>(s.role);
    return -1;
}

// ---- The chain an eye's post ran this frame ----

// Each role seen (its first draw in the eye's post), in the order seen, its input slot found (the texture the pass
// before wrote; the resolve's: the eye's multisampled scene colour).
struct W4ChainSeen {
    bool seen[kW4Roles] = {};
    int order[kW4Roles] = {};  // the draw's index in the eye's post when seen
    bool linked[kW4Roles] = {};
};

// Whether the chain can be replayed up to `upTo` (the tone pass or the final): the required roles seen, in order, each
// seen one's input the pass before's output. `why` says what's missing.
inline bool w4_chain_ok(const W4ChainSeen& c, W4Role upTo, std::string* why = nullptr) {
    std::string w;
    int last = -1;
    for (int r = 0; r <= static_cast<int>(upTo); ++r) {
        const W4RoleFacts f = w4_role_facts(static_cast<W4Role>(r));
        if (!c.seen[r]) {
            if (f.required) {
                w = printf_string("no %s pass seen", w4_role_name(static_cast<W4Role>(r)));
                break;
            }
            continue;
        }
        if (c.order[r] <= last) {
            w = printf_string("the %s pass came before the pass it follows", w4_role_name(static_cast<W4Role>(r)));
            break;
        }
        if (!c.linked[r]) {
            w = r == static_cast<int>(W4Role::Resolve)
                    ? std::string("the resolve pass can't be replayed (it doesn't read the eye's widened multisampled "
                                  "scene colour, or has no pixel-position twin, or binds a constant buffer with an offset)")
                    : printf_string("the %s pass doesn't read the output of the pass before it",
                                    w4_role_name(static_cast<W4Role>(r)));
            break;
        }
        last = c.order[r];
    }
    if (why)
        *why = w;
    return w.empty();
}

// ---- The probe: the game's interpolants over the eye (2x2 pixels; texel (i, j) at eye UV ((i + 0.5) / 2, (j + 0.5) / 2))

// One interpolant's affine map from its three probe texels (00, 10, 01): the value at eye UV (u, v). W4's vertex shader
// does the same on the GPU.
inline void w4_probe_at(const float (&p00)[2], const float (&p10)[2], const float (&p01)[2], float u, float v,
                        float (&out)[2]) {
    const float su = (u - 0.25f) / 0.5f, sv = (v - 0.25f) / 0.5f;
    for (int k = 0; k < 2; ++k)
        out[k] = p00[k] + (p10[k] - p00[k]) * su + (p01[k] - p00[k]) * sv;
}

// The probe's interpolant as a line: "a + b u + c v" each component.
inline std::string w4_probe_text(const float (&p00)[2], const float (&p10)[2], const float (&p01)[2]) {
    float o[2], ou[2], ov[2];
    w4_probe_at(p00, p10, p01, 0, 0, o);
    w4_probe_at(p00, p10, p01, 1, 0, ou);
    w4_probe_at(p00, p10, p01, 0, 1, ov);
    return printf_string("(%.5g %+.5g u %+.5g v, %.5g %+.5g u %+.5g v)", o[0], ou[0] - o[0], ov[0] - o[0], o[1],
                         ou[1] - o[1], ov[1] - o[1]);
}

// ---- The replay check: the replayed post on the EYE's own scene over the focus rectangle, against the eye's final ----

// The game's post replayed exactly reproduces the eye's final there (the dither and the fades included): within float
// rounding at a few pixels' 8-bit steps.
inline constexpr double kW4CheckMean = 0.5, kW4CheckP95 = 2.0, kW4CheckRim = 1.5;

inline bool w4_check_pass(const W3Measure& m, std::string* why = nullptr) {
    std::string w;
    const auto fail = [&](const std::string& s) { w += (w.empty() ? "" : "; ") + s; };
    if (m.cells < kW3MinCells)
        fail(printf_string("%zu cells compared (under %zu)", m.cells, kW3MinCells));
    if (!(m.mean <= kW4CheckMean))
        fail(printf_string("mean %.2f over %.1f", m.mean, kW4CheckMean));
    if (!(m.p95 <= kW4CheckP95))
        fail(printf_string("95th percentile %.2f over %.1f", m.p95, kW4CheckP95));
    if (m.seamMeasured && !(m.rimDiff <= kW4CheckRim))
        fail(printf_string("the rim %.2f off the eye (over %.1f)", m.rimDiff, kW4CheckRim));
    if (why)
        *why = w;
    return w.empty();
}

// ---- The split: the judge's error by its parts ----

// What a focus compare's error is made of with W4: the replay's own (the check on the eye's own scene: the post's
// per-pixel passes), the scene at the focus density (W3's room-vs-eye compare: the scene before any post), and the
// rest (what the density changes through the post: detail, aliasing, highlights smaller than an eye pixel blooming as
// the eye's average). The glare layer is the eye's own (0 by construction); the HUD and the apps are drawn in the scene.
struct W4Split {
    bool judge = false, check = false, scene = false;
    W3Measure judgeM, checkM, sceneM;
};

inline std::string w4_split_text(const W4Split& s) {
    std::string t = printf_string(
        "the judge (the focus picture vs the eye's final) %s; of it: the post replayed on the eye's own scene (the "
        "replay's own error: tone, colour matrix, gamma, dither, fades) %s; the scene at the focus density (W3's room vs "
        "eye scene colour) %s; the glare layer: the eye's own (shared, 0 by construction); the HUD and the apps: drawn in "
        "the scene (in both)",
        s.judge ? printf_string("mean %.2f, p95 %.2f, rim %.2f (offset %+.2f)", s.judgeM.mean, s.judgeM.p95,
                                s.judgeM.rimDiff, s.judgeM.rimOffset)
                      .c_str()
                : "not measured",
        s.check ? printf_string("mean %.2f, p95 %.2f", s.checkM.mean, s.checkM.p95).c_str() : "not measured",
        s.scene ? printf_string("mean %.2f, p95 %.2f", s.sceneM.mean, s.sceneM.p95).c_str() : "not measured");
    if (s.judge && s.check && s.scene) {
        const double rest = std::max(0.0, s.judgeM.mean - s.checkM.mean - s.sceneM.mean);
        const char* largest = s.checkM.mean >= s.sceneM.mean && s.checkM.mean >= rest ? "the replay"
                              : s.sceneM.mean >= rest                                ? "the scene's density"
                                                                                     : "the post at the other density";
        t += printf_string("; the rest (the post at the focus density) about %.2f; the largest part: %s", rest, largest);
    }
    return t;
}

// ---- The verdict ----

struct W4Tally {
    uint64_t views = 0;        // focus pictures composed (two a frame)
    uint64_t replayed = 0;     // ... of them W4's
    uint64_t fellBack = 0;     // ... W3's transfer instead (the reasons said in the log)
    std::string chain;         // the chain as last seen ("resolve 2852... -> ..."), empty: never
    W3Compares judge;          // W3's focus compares while W4 was on (the judge, its thresholds unchanged)
    W3Compares check;          // the replay checks (kW4Check*)
    uint64_t checkFail = 0;
    double gpuMs = 0;          // W4's GPU work a frame (the probes and the replays, timed frames)
    uint64_t gpuFrames = 0;
    double cpuMs = 0;          // W4's CPU time a frame
    uint64_t savedFails = 0;   // failing compares' pictures saved (ac_save)
};

inline constexpr double kW4MinReplayedShare = 0.99;

inline std::string w4_verdict(const W4Tally& t, bool& pass) {
    std::string failed;
    const auto fail = [&](const std::string& why) { failed += (failed.empty() ? "" : "; ") + why; };
    if (!t.replayed)
        fail("no focus picture made by the replayed post");
    else if (static_cast<double>(t.replayed) < kW4MinReplayedShare * static_cast<double>(t.views))
        fail(printf_string("%llu of %llu focus pictures by W3's transfer (over 1%%)",
                           static_cast<unsigned long long>(t.views - t.replayed), static_cast<unsigned long long>(t.views)));
    if (t.check.fail)
        fail(printf_string("%llu replay checks failed", static_cast<unsigned long long>(t.check.fail)));
    if (t.check.pass < kW2MinCompares)
        fail(printf_string("too few replay checks yet (%llu PASS, %llu wanted)", static_cast<unsigned long long>(t.check.pass),
                           static_cast<unsigned long long>(kW2MinCompares)));
    if (t.judge.fail)
        fail(printf_string("W3 focus compares failed: %llu", static_cast<unsigned long long>(t.judge.fail)));
    if (t.judge.pass < kW2MinCompares)
        fail(printf_string("too few W3 focus compares yet (%llu PASS, %llu wanted)",
                           static_cast<unsigned long long>(t.judge.pass), static_cast<unsigned long long>(kW2MinCompares)));
    pass = failed.empty();
    return printf_string(
        "W4: the focus picture by the game's own post replayed on the focus view (%s): %llu of %llu focus pictures "
        "(%llu by W3's transfer); %s; %s; GPU %s; CPU %.3f ms a frame; %llu failing compares' pictures saved -> %s",
        t.chain.empty() ? "no chain seen" : t.chain.c_str(), static_cast<unsigned long long>(t.replayed),
        static_cast<unsigned long long>(t.views), static_cast<unsigned long long>(t.fellBack),
        t.check.text("the replay checks (the post replayed on the eye's own scene vs the eye's final)", false).c_str(),
        t.judge.text("W3 focus picture vs the eye's final (the judge)", true).c_str(),
        t.gpuFrames ? printf_string("%.3f ms a frame for W4's probes and replays (%llu timed)", t.gpuMs,
                                    static_cast<unsigned long long>(t.gpuFrames))
                          .c_str()
                    : "not timed yet",
        t.cpuMs, static_cast<unsigned long long>(t.savedFails),
        pass ? "PASS (the focus picture is the game's own post on the focus view; no seam at the box's edge)"
             : ("CHECK (" + failed + ")").c_str());
}

}  // namespace acmod
