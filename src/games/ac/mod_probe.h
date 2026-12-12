// Assetto Corsa's mod: the log-only D3D11 probe (ac_probe, off by default: a diagnostic), observing the game through the
// SDK's D3D11 hooks, which the mod installs once for it and W0 (mod_hooks.h). It changes nothing the game draws.
// mod_probe_logic.h has the rules. Besides ac_probe's first frames, it describes the scene frames ac_probe_at names
// (600 and 1500 unless set: driving frames), whatever ac_probe says, each pass marked with what W0's tracker decided
// there (W0 runs first on every call, so its frame and its decisions are the probe's).
//
// Threads: settings, offered(), attach() and detach() come on the threads the OpenXR calls come on, attach before the
// hooks go in and detach after they are out; frame_end() on xrEndFrame's; the observers on the game's render thread (its
// immediate context). The render thread owns the frame's outline; the others only touch atomics.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "mod_api.h"
#include "mod_probe_logic.h"

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Buffer;

namespace acmod {

class W0;

class Probe {
public:
    explicit Probe(const SqvfrHost* host) : host_(host) {}
    Probe(const Probe&) = delete;
    Probe& operator=(const Probe&) = delete;

    void configure(const ProbeSettings& settings);
    bool on() const { return settings_.on; }
    // The scene frames still to describe (ac_probe_at), as the launch's first configure set them.
    const std::vector<uint64_t>& at_pending() const { return atPending_; }
    // W0, whose tracker's decisions the described passes are marked with (null: none this session). Before attach.
    void set_cut(const W0* w0) { cut_ = w0; }
    const ProbeSettings& settings() const { return settings_; }
    void offered(uint32_t width, uint32_t height);
    // The session's device and context (kept until detach). False: nothing to observe (off, or finished).
    bool attach(ID3D11Device* device, ID3D11DeviceContext* context);
    void detach();
    void frame_end();
    void fault(const char* where);
    // Nothing left to observe this process (its frames described, no summaries).
    bool finished() const { return done_.load(); }

    // The observers' work (mod_hooks.cpp's thunks call these on the render thread).
    void on_targets(void* context, uint32_t count, void* const* rtvs, void* dsv);
    void on_draw(void* context, const SqvfrDrawCall* call);
    void on_unmap(void* context, void* resource);
    void on_update(void* context, void* resource);
    void on_resolve(void* context, void* source);
    void on_bind(void* context, int32_t entry, uint32_t start, uint32_t count, void* const* items);
    void on_clear(void* context, void* view, bool depth);

private:
    enum class Mode { Idle, Describe, Sample, DescribeAt };
    static constexpr int kSlots = 14;  // constant-buffer slots 0-13 looked at
    struct Writes {
        uint32_t map = 0, update = 0;
    };
    // What an eye's first scene draw had bound (a scene group that starts an eye by either rule).
    struct EyeStart {
        uint32_t pass = 0;
        uint32_t vsSizes[kSlots] = {};  // byte size per slot, 0 none
        uint32_t psSizes[kSlots] = {};
        const void* slot13 = nullptr;
    };
    // One eye's cbCamera, copied on the GPU at its first draw and read back frames later.
    struct CameraCopy {
        ID3D11Buffer* staging = nullptr;
        uint64_t frame = 0;
        uint32_t pass = 0;
        const void* buffer = nullptr;
        bool read = false, zero = false;
        uint8_t bytes[kCameraBytes] = {};
    };
    // A described frame's two eyes (their first scene groups), for the camera lines once the copies are back.
    struct FrameEyes {
        uint64_t frame = 0;
        uint32_t pass[2] = {};
        bool logged = false;
    };

    void log(const std::string& line) const;
    void release_copies(bool sayLost);
    void tick(void* context);
    void begin_frame(uint64_t frame);
    void finish_frame();
    void describe_finished_frame(bool at);
    void summarize_finished_frame();
    Target describe_view(void* view, bool depth);
    void scene_draw(ID3D11DeviceContext* context, Pass& pass);
    void pass_reads(ID3D11DeviceContext* context, Pass& pass);
    void eye_start(ID3D11DeviceContext* context, const Pass& pass, bool describe);
    void try_read_copies(ID3D11DeviceContext* context);
    void log_cameras();
    const CameraCopy* copy_for(uint64_t frame, uint32_t pass) const;
    bool copies_pending() const;

    const SqvfrHost* host_;
    ProbeSettings settings_;
    std::atomic<uint32_t> offeredW_{0}, offeredH_{0};

    // The session: the device kept, the context observed.
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    bool attached_ = false;
    uint32_t sessions_ = 0;

    // xrEndFrame's counter, and the render thread's view of it.
    std::atomic<uint64_t> frame_{0};
    std::atomic<bool> done_{false};  // nothing left to observe this process

    // The render thread's own (reset at each install).
    uint64_t current_ = UINT64_MAX;
    Mode mode_ = Mode::Idle;
    bool quiet_ = false;  // no eye in kQuietAfter frames: only every ac_probe_every-th frame looks again
    uint32_t framesWithoutEye_ = 0;
    FrameOutline outline_;
    std::unordered_map<const void*, Target> views_;
    std::unordered_map<const void*, Writes> writes_;
    std::vector<EyeStart> starts_;
    uint32_t startTaken_ = UINT32_MAX;  // the pass whose first draw was looked at as an eye start
    const void* vsSlot13_ = nullptr;
    const void* camera_ = nullptr;  // cbCamera as recognised (compared only)
    std::vector<CameraCopy> copies_;
    std::vector<FrameEyes> frameEyes_;
    uint64_t summaryFrame_ = 0;
    std::chrono::steady_clock::time_point summaryTime_{};

    // Across sessions (the process).
    const W0* cut_ = nullptr;  // W0 (its tracker's notes)
    std::vector<uint64_t> atPending_;  // ac_probe_at's frames not described yet
    bool atConfigured_ = false;
    uint64_t sceneFrames_ = 0;      // frames with an eye-size MSAA depth clear (counted while ac_probe_at has frames left)
    bool eyeClearThisFrame_ = false;
    bool sampleToo_ = false;        // a described frame that is also ac_probe's summary frame
    uint32_t described_ = 0;
    uint16_t vsEver_ = 0, psEver_ = 0;  // constant-buffer slots bound at the described frames' eye scene draws
    bool noEyeSaid_ = false;
    bool slot13Said_ = false;
    uint64_t slot13Binds_ = 0;
    bool faultSaid_ = false;
};

}  // namespace acmod
