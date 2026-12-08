// sim-qvfr-ac.dll: Sim-QVFR's own mod for Assetto Corsa (acs.exe, D3D11, VR through OpenVR -> OpenComposite -> OpenXR),
// built with the mod SDK alone (mod_api.h, mod.hpp) like any community mod: it reaches the core only through the host
// table. Stage W0 of its QVFR, "widened MSAA buffers only" (mod_w0.h): the layer offers the game the periphery's eye
// size (qvfr_focus_own_targets) and the game renders each eye exactly as it natively would at that size; only its
// eye-size multisampled textures are created wider (the room a focus view will take); the headset shows the eyes as the
// game drew them (no atlas: nothing composed). The multi-view shader service is installed with device creation kept
// hooked, its twins at slots 8 and 9 (counted, not bound), the MS-dims twins swapped in for the game's readers of a
// widened texture's size, asked-size copies for the game's shaders the service never saw made (its seen marks), and the
// game's copies and resolves between a widened texture and one of the asked size done on the eye's part (D3D11 drops
// them). The log-only probe (mod_probe.h) stays as a diagnostic: its first frames off by default
// (ac_probe), two driving frames described by default (ac_probe_at, an ini-only key: "600,1500" unless set; "none" for
// none). [mod_ac] keys: settings.json.
//
// Stage W1 (0.4.0, ac_w1, default 0; mod_w1_logic.h): every scene draw into the widened targets also draws a second view
// into the room beside the eye (NVIDIA's multi-view rendering through the twins at vertex slot 8, or instancing), with
// the eye's own camera, checked against the eye's part; the eye's part, and the headset, stay as W0's (stock).
#include <cmath>
#include <cstring>

#include <d3d11.h>

#include "mod.hpp"
#include "mod_hooks.h"
#include "mod_probe.h"
#include "mod_w0.h"

namespace {

constexpr const char* kGameId = "ac";
constexpr const char* kVersion = "0.4.0";
// The multi-view twins' remap slots: the game binds a 1344-byte buffer at VS slot 13 (the default) in its eye passes;
// slots 8 (vertex) and 9 (pixel) are free there (the probe's census of the stock game). The pixel slot's buffer holds
// both pixel twins' constants (mod_multi_view.hpp MultiViewPixelConstants).
constexpr uint32_t kVertexRemapSlot = 8, kPixelRemapSlot = 9;

// Each entry the core calls is wrapped: nothing thrown crosses the ABI.
template <class F> void safely(const SqvfrHost* host, const char* where, F&& f) {
    try {
        f();
    } catch (...) {
        if (host && host->log) {
            const std::string line = std::string("ac: an exception in ") + where + ": ignored";
            host->log(SQVFR_LOG_INFO, line.c_str());
        }
    }
}

// The core has what W0 needs: texture widening (and the MS-dims twins with it) and the D3D11 hooks.
bool core_has_w0(const SqvfrHost* h) {
    return h && h->size >= offsetof(SqvfrHost, texture_widened) + sizeof(h->texture_widened) && h->texture_widen &&
           h->texture_widened && h->d3d11_hooks_install && h->d3d11_hooks_uninstall && h->d3d11_hooks_rescan;
}

class AssettoCorsa final : public sqvfr::Mod {
public:
    explicit AssettoCorsa(const SqvfrHost* host) : host_(host), probe_(host), w0_(host) {}

    // QVFR (W0): on with a core that has the entries it needs, else the game as stock.
    int32_t has_qvfr() override { return core_has_w0(host_) ? 1 : 0; }
    // Composed by the D3D11 compositor, as separate views (one image per eye, submitted full-rect by OpenComposite), the
    // focus views the mod's own images: the layer offers the periphery's size alone. W0 hands no atlas (null each
    // frame): the headset shows the two eyes as the game drew them.
    int32_t qvfr_composable() override { return 0; }
    int32_t qvfr_compose_d3d11() override { return 1; }
    int32_t qvfr_separate_views() override { return 1; }
    int32_t qvfr_focus_own_targets() override { return 1; }
    void* qvfr_views_atlas_rects(void* const (&)[2], const int32_t (&)[2][4], float (&)[4][4]) override { return nullptr; }
    // The room follows the launch's layout: live resolution waits for a later stage.
    int32_t qvfr_live_resolution() override { return 0; }
    // OpenComposite games destroy swapchains off the frame thread in some runtimes (ACC); AC's measured runs did it on
    // the frame thread, where this changes nothing (the core defers only a destroy on another thread).
    int32_t defer_swapchain_destroy() override { return 1; }
    int32_t observes_d3d11() override { return 1; }

    void instance_created(const wchar_t* ini, const wchar_t* mode) override {
        safely(host_, "instance_created", [&] {
            configure();
            install_multi_view(ini);
            std::string at;
            for (uint64_t n : probe_.at_pending())
                at += acmod::printf_string("%s%llu", at.empty() ? "" : ",", static_cast<unsigned long long>(n));
            log(acmod::printf_string("ac: mod %s (SDK, ABI %u): W0, the eye-size multisampled textures widened (%s); W1 %s; "
                                     "the core's mode %ls; probe %s, scene frames described (ac_probe_at) %s",
                                     kVersion, SQVFR_ABI_VERSION,
                                     core_has_w0(host_) ? "the game renders each eye at the periphery's size, as stock"
                                                        : "off: this core lacks entries it needs",
                                     w0_.w1_settings().on ? "on (ac_w1 1: a second view into the room, the eye's own "
                                                            "camera; the headset still shows the eyes as stock)"
                                                          : "off (ac_w1 0)",
                                     mode && *mode ? mode : L"?", probe_.settings().on ? "on" : "off",
                                     at.empty() ? "none" : at.c_str()));
        });
    }
    bool qvfr_start(const SqvfrQvfrStart& start) override {
        bool ok = false;
        safely(host_, "qvfr_start", [&] {
            configure();
            ok = core_has_w0(host_);
            if (!ok) {
                sqvfr::qvfr_off(host_, SQVFR_QVFR_OFF_RENDERING, "ac: this core has no texture widening (W0)");
                return;
            }
            acmod::LayoutScales l;
            if (start.layout) {
                const SqvfrLayout lay = sqvfr::read_sized(start.layout);
                l = {lay.outer, lay.focus, lay.focusHeight, lay.cropWidth > 0 ? lay.cropWidth : 1.0,
                     lay.cropHeight > 0 ? lay.cropHeight : 1.0};
            }
            w0_.started(l);
            const acmod::W0Settings& s = w0_.settings();
            log(acmod::printf_string("ac: QVFR started: W0 (periphery %.2f, focus %.2f x %.2f of the native eye, crop %.2f x "
                                     "%.2f); ac_widen %d, ac_room_percent %u, ac_widen_report_asked %d, ac_save %d, "
                                     "ac_unseen_copy %d, ac_widen_any_bind %d, ac_copy_fix %d, ac_depth_copy_fix %d, "
                                     "ac_stretch_measure %d, ac_dump_shaders %d, ac_sample_scale %d%s",
                                     l.outer, l.focus, l.focusHeight, l.cropWidth, l.cropHeight, s.widen ? 1 : 0,
                                     s.roomPercent, s.reportAsked ? 1 : 0, s.save ? 1 : 0, s.unseenCopy ? 1 : 0,
                                     s.anyBind ? 1 : 0, s.copyFix ? 1 : 0, s.depthCopyFix ? 1 : 0,
                                     s.stretchMeasure ? 1 : 0, s.dumpShaders ? 1 : 0, s.sampleScale ? 1 : 0,
                                     s.sampleScaleFail ? " (ac_sample_scale_fail 1: the twin bound with scale 1, a test)"
                                                       : ""));
            const acmod::W1Settings& w1 = w0_.w1_settings();
            log(acmod::printf_string("ac: W1: ac_w1 %d, ac_w1_instancing %d, ac_w1_ab %d, ac_w1_views_per_draw %d, "
                                     "ac_w1_pixel_twins %d",
                                     w1.on ? 1 : 0, w1.instancing ? 1 : 0, w1.ab ? 1 : 0, w1.viewsPerDraw ? 1 : 0,
                                     w1.pixelTwins ? 1 : 0));
        });
        return ok;
    }
    void views_offered(uint32_t width, uint32_t height) override {
        safely(host_, "views_offered", [&] {
            probe_.offered(width, height);
            log(acmod::printf_string("ac mvr: the layer offered %ux%u per eye (the periphery's size; the game draws each "
                                     "eye over all of it)",
                                     width, height));
            if (core_has_w0(host_) && w0_.active())
                log("ac mvr: " + w0_.offered(width, height));
        });
    }
    void d3d11_session(void* device) override {
        safely(host_, "d3d11_session", [&] {
            configure();  // again: each session reads the settings
            auto* d = static_cast<ID3D11Device*>(device);
            if (!d)
                return;
            if (mvsInstalled_ && host_->multi_view_shaders_device)
                host_->multi_view_shaders_device(device);
            if (acmod::hooks_installed() || context_)  // a session that never ended: start clean
                end_session();
            d->GetImmediateContext(&context_);
            if (!context_)
                return;
            const bool w0On = w0_.active();
            if (w0On)
                w0_.attach(d, context_);
            w0Attached_ = w0On;
            probe_.set_cut(w0On ? &w0_ : nullptr);
            probeAttached_ = probe_.attach(d, context_);
            if (!w0Attached_ && !probeAttached_) {
                end_session();
                return;
            }
            if (!acmod::hooks_install(host_, context_, w0Attached_ ? &w0_ : nullptr, probeAttached_ ? &probe_ : nullptr)) {
                log("ac: the core refused the D3D11 hooks (its log says why): W0 doesn't observe this session");
                end_session();
                return;
            }
            log(acmod::printf_string("ac: session %u: observing the game's immediate context (%s%s%s)", ++sessions_,
                                     w0Attached_ ? "W0" : "", w0Attached_ && probeAttached_ ? ", " : "",
                                     probeAttached_ ? "the probe" : ""));
        });
    }
    void session_destroyed() override {
        safely(host_, "session_destroyed", [&] { end_session(); });
    }
    void frame_end() override {
        safely(host_, "frame_end", [&] {
            probe_.frame_end();
            w0_.frame_end();
            if (mvsInstalled_ && host_->multi_view_shaders_frame_end)
                host_->multi_view_shaders_frame_end();
            if (!acmod::hooks_installed())
                return;
            if (probeAttached_ && probe_.finished() && !w0Attached_) {
                end_session();
                log("ac probe: finished: hooks removed for the rest of the session");
                return;
            }
            host_->d3d11_hooks_rescan();
        });
    }

private:
    // The settings: at xrCreateInstance and again at each session's start, from the launch's ini (the run's settings
    // copy doesn't change while the game runs: a change in the launcher reaches the next launch).
    void configure() {
        acmod::ProbeSettings p = acmod::probe_settings(toggle("ac_probe"), sqvfr::setting_int(host_, "ac_probe_frames", -1),
                                                       sqvfr::setting_int(host_, "ac_probe_every", -1));
        std::string at;
        if (sqvfr::setting(host_, "ac_probe_at", at))
            p.at = acmod::probe_at(at);
        probe_.configure(p);
        w0_.configure(acmod::w0_settings(toggle("ac_widen"), sqvfr::setting_int(host_, "ac_room_percent", -1),
                                         toggle("ac_widen_report_asked"), toggle("ac_save"), toggle("ac_unseen_copy"),
                                         toggle("ac_widen_any_bind"), toggle("ac_copy_fix"),
                                         toggle("ac_depth_copy_fix"), toggle("ac_stretch_measure"),
                                         toggle("ac_dump_shaders"), toggle("ac_sample_scale"),
                                         toggle("ac_sample_scale_fail")));
        w0_.save_at(p.at);
        w0_.configure_w1(acmod::w1_settings(toggle("ac_w1"), toggle("ac_w1_instancing"), toggle("ac_w1_ab"),
                                            toggle("ac_w1_views_per_draw"), toggle("ac_w1_pixel_twins")));
    }
    int toggle(const char* key) const {
        std::string v;
        if (sqvfr::setting(host_, key, v) && (v == "1" || v == "0"))
            return v == "1";
        return -1;
    }
    // The multi-view shader service, once per process, before the game uses its device again: the game's device was
    // made before the layer loaded (its device and swap chain first, then OpenVR -> OpenComposite -> OpenXR), so it is
    // adopted at the first call its own code makes on it (SQVFR_MVS_ADOPT_EXISTING_DEVICE); device creation kept hooked
    // past the first session for any device it makes later; the twins at slots 8 and 9, pixel-position twins and
    // MS-dims twins on, and every shader it sees made marked (SQVFR_MVS_MARK_SEEN: an unmarked one was made before the
    // adoption, W0's asked-size copies serve it). W0 binds none of the scene twins.
    void install_multi_view(const wchar_t* ini) {
        if (mvsInstalled_ || mvsTried_ || !core_has_w0(host_) || !host_->multi_view_shaders_install)
            return;
        mvsTried_ = true;
        const bool slots = sqvfr::multi_view_shaders_slots(host_, kVertexRemapSlot, kPixelRemapSlot);
        if (host_->multi_view_shaders_option) {
            host_->multi_view_shaders_option(SQVFR_MVS_KEEP_DEVICE_HOOKS, 1);
            host_->multi_view_shaders_option(SQVFR_MVS_ADOPT_EXISTING_DEVICE, 1);
            host_->multi_view_shaders_option(SQVFR_MVS_PIXEL_POSITION_TWINS, 1);
            host_->multi_view_shaders_option(SQVFR_MVS_MS_DIMS_TWINS, 1);
            host_->multi_view_shaders_option(SQVFR_MVS_MARK_SEEN, 1);
            // ac_sample_scale (0.3.7): the sample-scale twins and the shaders' declared registers (an older core ignores
            // both: the stretch alone, as 0.3.6).
            if (w0_.settings().sampleScale) {
                host_->multi_view_shaders_option(SQVFR_MVS_SAMPLE_SCALE_TWINS, 1);
                host_->multi_view_shaders_option(SQVFR_MVS_SHADER_RESOURCES, 1);
            }
            // ac_dump_shaders (ini only, a developer's): every shader the service sees made written to the captures
            // folder's shaders folder (an older core ignores the option).
            if (w0_.settings().dumpShaders)
                host_->multi_view_shaders_option(SQVFR_MVS_DUMP_SHADERS, 1);
        }
        mvsInstalled_ = host_->multi_view_shaders_install(ini, 1, 0) != 0;
        log(acmod::printf_string("ac mvr: multi-view shader service %s (twins at vertex slot %u, pixel slot %u%s; the "
                                 "game's existing device adopted at its first call; device creation kept hooked past the "
                                 "first session; pixel-position and MS-dims twins on%s, shaders seen made marked%s); the "
                                 "scene twins bound only by W1 (ac_w1)",
                                 mvsInstalled_ ? "installed" : "not installed (the core's log says why)", kVertexRemapSlot,
                                 kPixelRemapSlot, slots ? "" : ": the slots were refused, the core's defaults stay",
                                 w0_.settings().sampleScale ? ", sample-scale twins and resource records on (ac_sample_scale)"
                                                            : "",
                                 w0_.settings().dumpShaders
                                     ? "; ac_dump_shaders 1: every shader seen made written to the captures folder's "
                                       "shaders folder as vs-/ps-<hash>.dxbc"
                                     : ""));
    }
    void end_session() {
        acmod::hooks_uninstall(host_);  // the observers waited out: the parts are let go after it
        if (probeAttached_)
            probe_.detach();
        if (w0Attached_)
            w0_.detach();
        probeAttached_ = w0Attached_ = false;
        probe_.set_cut(nullptr);
        if (context_) {
            context_->Release();
            context_ = nullptr;
        }
    }
    void log(const std::string& line) const {
        if (host_ && host_->log)
            host_->log(SQVFR_LOG_INFO, line.c_str());
    }

    const SqvfrHost* host_;
    acmod::Probe probe_;
    acmod::W0 w0_;
    ID3D11DeviceContext* context_ = nullptr;
    bool probeAttached_ = false, w0Attached_ = false, mvsInstalled_ = false, mvsTried_ = false;
    uint32_t sessions_ = 0;
};

}  // namespace

extern "C" __declspec(dllexport) const SqvfrMod* sqvfr_mod_entry(const SqvfrHost* host) {
    if (!host || host->abi != SQVFR_ABI_VERSION || host->size < sizeof(uint32_t) * 3 || !host->gameId ||
        std::strcmp(host->gameId, kGameId) != 0)
        return nullptr;
    try {
        static AssettoCorsa mod(host);
        static const SqvfrMod table = sqvfr::mod_table(mod, kGameId);
        return &table;
    } catch (...) {
        return nullptr;
    }
}
