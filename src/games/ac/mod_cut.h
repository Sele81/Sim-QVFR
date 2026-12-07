// Assetto Corsa's mod: S1 of its QVFR, "room and cut". The layer offers the game a wider image (the room beside each eye
// that a focus view will take); the game sizes its eye targets from it, and this draws each eye's scene into the eye's
// corner of them (SqvfrHost::view_rect_in_image): in an eye's scene part (mod_cut_logic.h's tracker, v2: the shape from
// the frames before, continuously) every viewport and
// scissor that is exactly the whole image becomes the eye's rect, and with ac_cut_mips the mid-scene downsample chain's
// full-level viewports their level of it; the post runs as the game wrote it, over the whole image, so the eye's final
// 8-bit target holds the eye in its corner, which the core submits (qvfr_eye_extent). No focus view yet.
//
// The in-run A/B: every ac_cut_every-th frame is drawn uncut (the stock picture over the whole wider image, submitted
// whole); eye 0's corner of the cut frame right before it, copied, is compared with the uncut frame's whole image
// (SqvfrHost::compare_regions) at the scene's resolve and at the final target.
//
// Threads: the observers run on the game's render thread (its immediate context) and own the frame's state; the OpenXR
// calls (settings, offered, attach/detach under the hooks' install, frame_end, eye_extent) touch atomics only.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "mod_api.h"
#include "mod_cut_logic.h"

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11DeviceContext1;
struct ID3D11Buffer;
struct ID3D11Texture2D;

namespace acmod {

class Cut {
public:
    explicit Cut(const SqvfrHost* host) : host_(host) {}
    Cut(const Cut&) = delete;
    Cut& operator=(const Cut&) = delete;

    void configure(const CutSettings& settings) { settings_ = settings; }
    const CutSettings& settings() const { return settings_; }
    // QVFR started (qvfr_start): the rects can be asked for from here.
    void started(bool on) { started_.store(on); }
    bool active() const { return started_.load() && !off_.load(); }
    void offered(uint32_t width, uint32_t height);
    // xrLocateViews: view 0's (the left eye's) FOV tangents, to say which span is which eye.
    void left_fov(double tanLeft, double tanRight);
    // The session's device and context (AddRef'd by the caller; kept until detach). Before the hooks go in.
    void attach(ID3D11Device* device, ID3D11DeviceContext* context);
    // After the hooks are out: the session's objects let go.
    void detach();
    void frame_end();
    // qvfr_eye_extent: the part of each eye's image its final holds as of the last frame drawn (the eye's rect after a
    // cut frame, the whole image after an uncut one). False: the whole image (nothing cut yet, or off).
    bool eye_extent(uint32_t (&width)[2], uint32_t (&height)[2]) const;
    void fault(const char* where);

    // The probe's view (render thread, between the observers): the frame the cut is in (its first call of a new frame
    // finishes the one before), what the tracker decided for the pass bound now, and the last finished frame's eyes.
    void sync(void* context);
    uint64_t frame() const { return current_; }
    std::string pass_note() const;
    std::string frame_note(uint64_t frame) const;

    // The observers' work (render thread).
    void on_targets(void* context, uint32_t count, void* const* rtvs, void* dsv);
    void on_clear_depth(void* context, void* dsv, uint32_t flags);
    void on_draw(void* context);
    void on_clear_state(void* context);
    bool on_viewports(void* context, uint32_t count, const void* in, void* out);
    bool on_scissors(void* context, uint32_t count, const void* in, void* out);

private:
    struct EyeCopy {  // eye 0's corner of the cut frame before an uncut one
        ID3D11Texture2D* texture = nullptr;
        uint64_t frame = UINT64_MAX;
        bool full = false;  // a resolve of the whole scene (no resolve of the game's identified), its corner compared
    };
    struct CameraRead {
        ID3D11Buffer* staging = nullptr;
        uint64_t frame = 0;
        int eye = 0;
    };

    void log(const std::string& line) const;
    void tick(ID3D11DeviceContext* context);
    void begin_frame(uint64_t frame, ID3D11DeviceContext* context);
    void finish_frame(ID3D11DeviceContext* context);
    void summary(bool once);
    Target describe(void* view, bool depth, uint32_t* colours = nullptr) const;
    // The viewports / scissors to apply for the game's own under the current state (true: changed).
    bool filter_viewports(uint32_t count, const void* in, void* out, bool count_them);
    bool filter_scissors(uint32_t count, const void* in, void* out, bool count_them);
    void reapply(ID3D11DeviceContext* context);
    bool cutting() const;
    void eye_started(ID3D11DeviceContext* context);
    void post_started(ID3D11DeviceContext* context);
    void after_post_start_pass(ID3D11DeviceContext* context);
    void eye0_final_done(ID3D11DeviceContext* context);
    bool copy_region(ID3D11DeviceContext* context, ID3D11Texture2D* source, const Rect& r, EyeCopy& copy, bool resolve,
                     uint32_t format);
    void clear_room(ID3D11DeviceContext* context, void* rtv);
    void camera_copy(ID3D11DeviceContext* context);
    void read_cameras(ID3D11DeviceContext* context);
    void twin_census(ID3D11DeviceContext* context);
    void census_lines();
    void outcome_lines(const FrameResult& r);
    void release_copies();
    void save_pair(ID3D11DeviceContext* context, const char* kind, ID3D11Texture2D* a, const int32_t (&ra)[4],
                   ID3D11Texture2D* b, const int32_t (&rb)[4]);
    bool can_verdict() const;
    void collect_results(ID3D11DeviceContext* context);
    void go_off(const std::string& why);

    const SqvfrHost* host_;
    CutSettings settings_;
    std::atomic<bool> started_{false}, off_{false};
    std::atomic<uint32_t> offeredW_{0}, offeredH_{0};
    std::atomic<double> tanLeft_{0}, tanRight_{0};

    // The session (attach/detach).
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    ID3D11DeviceContext1* context1_ = nullptr;
    uint32_t sessions_ = 0;

    // xrEndFrame's count, the frame the render thread is in, and what the core submits (eye_extent).
    std::atomic<uint64_t> frame_{0};
    std::atomic<uint32_t> extentW_[2] = {}, extentH_[2] = {};
    std::atomic<bool> extentKnown_{false};

    // ---- The render thread's own ----
    uint64_t current_ = UINT64_MAX;
    Tracker tracker_;
    Rect eye_[2];          // each eye's rect in the image (view_rect_in_image)
    bool rects_ = false;
    uint64_t applied_ = 0;         // frames cutting was allowed in (the A/B's count)
    bool cutFrame_ = false;        // this frame is being cut (until it stops matching)
    bool uncutFrame_ = false;      // this frame is the A/B's uncut one
    bool beforeUncut_ = false;     // this frame's eye 0 is copied for the next one's compare
    bool eyeCut_[2] = {};          // anything of that eye's scene part cut this frame
    bool roomCleared_ = false;     // this eye's room cleared
    BindKind boundKind_ = BindKind::None;
    // The bound targets.
    uint32_t boundW_ = 0, boundH_ = 0;
    void* boundRtv_ = nullptr;
    void* boundResource_ = nullptr;
    uint32_t boundFormat_ = 0, boundSamples_ = 0;
    bool drawnSinceBind_ = false;
    // The game's own viewports and scissors (the filters' `in`), and what is applied.
    float gameVp_[16 * 6] = {};
    uint32_t gameVpCount_ = 0;
    int32_t gameSc_[16 * 4] = {};
    uint32_t gameScCount_ = 0;
    bool vpCut_ = false, scCut_ = false;  // what's applied differs from the game's
    float appliedVp_[4] = {};             // x, y, w, h applied when vpCut_
    // The post's start in eye 0: its resolve pass, then the final target.
    int postStartPending_ = -1;  // the eye whose post's first pass is bound (its draws not done yet)
    void* resolveResource_ = nullptr;
    uint32_t resolveFormat_ = 0;
    void* sceneResource_ = nullptr;
    uint32_t sceneFormat_ = 0;
    void* finalResource_ = nullptr;  // the target eye 0's post's last 8-bit pass drew into (so far this frame)
    uint32_t finalFormat_ = 0;
    bool finalPending_ = false;      // an eye-0 post 8-bit target bound, its first draw not yet seen
    uint32_t final8Passes_ = 0;      // eye 0's post's 8-bit passes this frame
    void* finalCopyResource_ = nullptr;  // A's: the cut frame's (compared only)
    uint32_t finalCopyPasses_ = 0;
    uint32_t abLines_ = 0, abOtherLines_ = 0;
    std::vector<SqvfrCompareResult> sceneResults_, finalResults_;  // compare_result's, for the verdict
    CutResult vpRule_ = CutResult::Kept;  // the rule that cut the viewport applied now
    SizeCounts scaledVp_;                 // the targets the any-size rule cut, by size
    std::vector<std::pair<uint32_t, uint32_t>> scaledSaid_;
    EyeCopy sceneCopy_, finalCopy_;
    uint32_t pairs_ = 0, pairsSaid_ = 0;
    bool verdictSaid_ = false;
    // Counters since the session's start (the summaries) and since the last summary.
    struct Counts {
        uint64_t vpFull = 0, vpMip = 0, scFull = 0, scMip = 0, vpScaled = 0, scScaled = 0;
        uint64_t mipLevels[16] = {};
        uint64_t framesCut = 0, framesUncut = 0, framesNoEyes = 0, framesSettling = 0;
        // Each eye's outcome (mod_cut_logic.h) in frames with spans; frames wrong as a whole and the rule's own.
        uint64_t eyesExact = 0, eyesEarly = 0, eyesLate = 0, eyesUnknown = 0, resumes = 0;
        uint64_t eyeOutcome[2][4] = {};  // per eye index, by Outcome (unknown, exact, early, late)
        uint64_t framesWrong = 0, framesRuleWrong = 0, framesBroken = 0, framesOtherEyes = 0, postStartChanged = 0;
        uint64_t roomClears = 0;
    } counts_;
    SizeCounts keptVp_, keptSc_;
    std::string lastWrong_;
    uint64_t summaryFrame_ = 0;
    std::chrono::steady_clock::time_point summaryTime_{};
    bool onceSaid_ = false;
    // The shape lines: once, then on each change, at most one a second (the changes between counted).
    uint64_t shapeChangesSaid_ = 0;
    std::chrono::steady_clock::time_point shapeSaidAt_{};
    bool shapeSaid_ = false;
    uint32_t outcomeLines_[4] = {};  // per outcome kind (early, late, broken/other eyes, post start changed): first few
    bool abVoidSaid_ = false;
    uint64_t sceneFrames_ = 0;  // frames with eye spans, the process's
    uint64_t lastFinished_ = UINT64_MAX;  // the frame last finished, and whether it was cut / the A/B's uncut one
    bool lastWasCut_ = false, lastWasUncut_ = false;
    // Which span is which eye (cbCamera's off-axis term, read back from a GPU copy at each eye's first scene draw).
    std::vector<CameraRead> cameraReads_;
    float offAxis_[2] = {};
    bool offAxisRead_[2] = {}, cameraSaid_ = false;
    bool firstSceneDraw_ = false;
    // The vertex shaders seen in the eyes' scene groups (sampled frames): their twins (the backend's GUID and the
    // other), the input layout bound with them (the service marks every layout it saw made: one without the mark was
    // made before it hooked the device), and their draws.
    struct VsInfo {
        bool nvTwin = false, instTwin = false;
        int layout = -1;  // -1 none bound, 0 bound without the service's mark (made before its hook), 1 marked
        uint64_t draws = 0;
        uint64_t firstFrame = 0;
    };
    std::map<const void*, VsInfo> shaders_;
    uint64_t censusDraws_ = 0, censusDrawsTwin_ = 0, censusFrames_ = 0, censusLastFrame_ = UINT64_MAX;
    bool censusSaid_ = false;
    bool faultSaid_ = false;
};

}  // namespace acmod
