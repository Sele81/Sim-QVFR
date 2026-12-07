// sim-qvfr-ac.dll: Sim-QVFR's own mod for Assetto Corsa (acs.exe, D3D11, VR through OpenVR -> OpenComposite -> OpenXR),
// built with the mod SDK alone (mod_api.h, mod.hpp) like any community mod: it reaches the core only through the host
// table. Stage S1 of its QVFR, "room and cut" (mod_cut.h): the game is offered each eye's image with room beside the eye
// (separate views with the multi-view layout), draws each eye's scene into the eye's corner, and the core submits that
// corner; every ac_cut_every-th frame is drawn uncut and compared with the cut one before it. No focus view yet. The
// multi-view shader service is installed (its twins at slots 8 and 9, counted, not yet used). The log-only probe
// (mod_probe.h) stays as a diagnostic: its first frames off by default (ac_probe), two driving frames described by
// default (ac_probe_at, an ini-only key: "600,1500" unless set; "none" for none). [mod_ac] keys: settings.json.
#include <cmath>
#include <cstring>

#include <d3d11.h>

#include "mod.hpp"
#include "mod_cut.h"
#include "mod_hooks.h"
#include "mod_probe.h"

namespace {

constexpr const char* kGameId = "ac";
constexpr const char* kVersion = "0.2.3";
// The multi-view twins' remap slots: the game binds a 1344-byte buffer at VS slot 13 (the default) in its eye passes;
// slots 8 (vertex) and 9 (pixel) are free there (the probe's census of the stock game).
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

// The core has what S1 needs: view_rect_in_image (the eye's rect in its image) and the D3D11 hooks.
bool core_has_s1(const SqvfrHost* h) {
    return h && h->size >= offsetof(SqvfrHost, view_rect_in_image) + sizeof(h->view_rect_in_image) &&
           h->view_rect_in_image && h->d3d11_hooks_install && h->d3d11_hooks_uninstall && h->d3d11_hooks_rescan;
}

class AssettoCorsa final : public sqvfr::Mod {
public:
    explicit AssettoCorsa(const SqvfrHost* host) : host_(host), probe_(host), cut_(host) {}

    // QVFR (S1: the room and the cut): on with a core that has the entries it needs, else the game as stock.
    int32_t has_qvfr() override { return core_has_s1(host_) ? 1 : 0; }
    // Composed by the D3D11 compositor, as separate views (one image per eye, submitted full-rect by OpenComposite).
    int32_t qvfr_composable() override { return 0; }
    int32_t qvfr_compose_d3d11() override { return 1; }
    int32_t qvfr_separate_views() override { return 1; }
    // The cut follows the launch's layout (its rects are the launch's): live resolution waits for a later stage.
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
            log(acmod::printf_string("ac: mod %s (SDK, ABI %u): S1, the room and the cut (%s; the tracker's shape from the "
                                     "frames before, continuously); the core's mode %ls; probe %s, scene frames described "
                                     "(ac_probe_at) %s",
                                     kVersion, SQVFR_ABI_VERSION,
                                     core_has_s1(host_) ? "each eye in its image's corner"
                                                        : "off: this core lacks entries it needs",
                                     mode && *mode ? mode : L"?", probe_.settings().on ? "on" : "off",
                                     at.empty() ? "none" : at.c_str()));
        });
    }
    bool qvfr_start(const SqvfrQvfrStart&) override {
        bool ok = false;
        safely(host_, "qvfr_start", [&] {
            configure();
            SqvfrRect r = {};
            ok = core_has_s1(host_) && sqvfr::view_rect_in_image(host_, 0, 1000, 1000, r);
            if (!ok) {
                sqvfr::qvfr_off(host_, SQVFR_QVFR_OFF_RENDERING,
                                "ac: no room beside the eyes in this launch's layout (multi-view's separate views)");
                return;
            }
            cut_.started(true);
            log(acmod::printf_string("ac: QVFR started: each eye in its image's corner (%.1f%% x %.1f%% of it, the launch's "
                                     "layout); ac_cut %d, ac_cut_mips %d, ac_cut_any_size %d, ac_cut_every %u, ac_cut_samples %u, "
                                     "ac_off_after %u, ac_cut_save %u",
                                     r.width / 10.0, r.height / 10.0, cut_.settings().cut ? 1 : 0,
                                     cut_.settings().mips ? 1 : 0, cut_.settings().anySize ? 1 : 0,
                                     cut_.settings().every, cut_.settings().samples, cut_.settings().offAfter,
                                     cut_.settings().save));
        });
        return ok;
    }
    void views_offered(uint32_t width, uint32_t height) override {
        safely(host_, "views_offered", [&] {
            probe_.offered(width, height);
            cut_.offered(width, height);
            log(acmod::printf_string("ac mvr: the layer offered %ux%u per eye (the image with room beside the eye)", width,
                                     height));
        });
    }
    void qvfr_note_views(const SqvfrView* views, uint32_t count) override {
        if (views && count >= 1)
            cut_.left_fov(std::tan(views[0].fov[0]), std::tan(views[0].fov[1]));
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
            const bool cutOn = cut_.active();
            if (cutOn)
                cut_.attach(d, context_);
            cutAttached_ = cutOn;
            probe_.set_cut(cutOn ? &cut_ : nullptr);
            probeAttached_ = probe_.attach(d, context_);
            if (!cutAttached_ && !probeAttached_) {
                end_session();
                return;
            }
            if (!acmod::hooks_install(host_, context_, cutAttached_ ? &cut_ : nullptr, probeAttached_ ? &probe_ : nullptr)) {
                log("ac: the core refused the D3D11 hooks (its log says why): the eyes are drawn whole this session");
                end_session();
                return;
            }
            log(acmod::printf_string("ac: session %u: observing the game's immediate context (%s%s%s)", ++sessions_,
                                     cutAttached_ ? "the cut" : "", cutAttached_ && probeAttached_ ? ", " : "",
                                     probeAttached_ ? "the probe" : ""));
        });
    }
    void session_destroyed() override {
        safely(host_, "session_destroyed", [&] { end_session(); });
    }
    void frame_end() override {
        safely(host_, "frame_end", [&] {
            probe_.frame_end();
            cut_.frame_end();
            if (mvsInstalled_ && host_->multi_view_shaders_frame_end)
                host_->multi_view_shaders_frame_end();
            if (!acmod::hooks_installed())
                return;
            if (probeAttached_ && probe_.finished() && !cutAttached_) {
                end_session();
                log("ac probe: finished: hooks removed for the rest of the session");
                return;
            }
            host_->d3d11_hooks_rescan();
        });
    }
    bool qvfr_eye_extent(uint32_t (&width)[2], uint32_t (&height)[2]) override {
        bool ok = false;
        safely(host_, "qvfr_eye_extent", [&] { ok = cut_.eye_extent(width, height); });
        return ok;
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
        cut_.configure(acmod::cut_settings(toggle("ac_cut"), toggle("ac_cut_mips"),
                                           sqvfr::setting_int(host_, "ac_cut_every", -1),
                                           sqvfr::setting_int(host_, "ac_cut_samples", -1),
                                           sqvfr::setting_int(host_, "ac_off_after", -1), toggle("ac_cut_any_size"),
                                           sqvfr::setting_int(host_, "ac_cut_save", -1)));
    }
    int toggle(const char* key) const {
        std::string v;
        if (sqvfr::setting(host_, key, v) && (v == "1" || v == "0"))
            return v == "1";
        return -1;
    }
    // The multi-view shader service, once per process, before the game makes its shaders: its twins read their remap at
    // slots 8 and 9 (the game uses 13). S1 doesn't bind them; the cut's census counts them.
    void install_multi_view(const wchar_t* ini) {
        if (mvsInstalled_ || mvsTried_ || !core_has_s1(host_) || !host_->multi_view_shaders_install)
            return;
        mvsTried_ = true;
        const bool slots = sqvfr::multi_view_shaders_slots(host_, kVertexRemapSlot, kPixelRemapSlot);
        // The game makes the device it renders with during loading, after OpenComposite's first session: device creation
        // stays hooked past it (only the game's own devices hooked then), so that device's shaders get their twins from
        // its creation. An older core ignores the option (the device hooked late, as before).
        if (host_->multi_view_shaders_option)
            host_->multi_view_shaders_option(SQVFR_MVS_KEEP_DEVICE_HOOKS, 1);
        mvsInstalled_ = host_->multi_view_shaders_install(ini, 1, 0) != 0;
        log(acmod::printf_string("ac mvr: multi-view shader service %s (twins at vertex slot %u, pixel slot %u%s; device "
                                 "creation kept hooked past the first session, SQVFR_MVS_KEEP_DEVICE_HOOKS); not bound in S1",
                                 mvsInstalled_ ? "installed" : "not installed (the core's log says why)", kVertexRemapSlot,
                                 kPixelRemapSlot, slots ? "" : ": the slots were refused, the core's defaults stay"));
    }
    void end_session() {
        acmod::hooks_uninstall(host_);  // the observers waited out: the parts are let go after it
        if (probeAttached_)
            probe_.detach();
        if (cutAttached_)
            cut_.detach();
        probeAttached_ = cutAttached_ = false;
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
    acmod::Cut cut_;
    ID3D11DeviceContext* context_ = nullptr;
    bool probeAttached_ = false, cutAttached_ = false, mvsInstalled_ = false, mvsTried_ = false;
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
