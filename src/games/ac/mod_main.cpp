// sim-qvfr-ac.dll: Sim-QVFR's own mod for Assetto Corsa (acs.exe, D3D11, VR through OpenVR -> OpenComposite -> OpenXR),
// built with the mod SDK alone (mod_api.h, mod.hpp) like any community mod: it reaches the core only through the host
// table. For now it gives the game no QVFR (has_qvfr 0: the game renders exactly as without Sim-QVFR) and runs a
// log-only D3D11 probe (mod_probe.h) to learn the frame's structure: [mod_ac] ac_probe, ac_probe_frames,
// ac_probe_every (settings.json).
#include <cstring>

#include "mod.hpp"
#include "mod_probe.h"

namespace {

constexpr const char* kGameId = "ac";
constexpr const char* kVersion = "0.1.0";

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

class AssettoCorsa final : public sqvfr::Mod {
public:
    explicit AssettoCorsa(const SqvfrHost* host) : host_(host), probe_(host) {}

    int32_t has_qvfr() override { return 0; }
    int32_t observes_d3d11() override {
        bool on = false;
        safely(host_, "observes_d3d11", [&] {
            configure();
            on = probe_.on();
        });
        return on ? 1 : 0;
    }

    void instance_created(const wchar_t*, const wchar_t*) override {
        safely(host_, "instance_created", [&] {
            configure();
            const acmod::ProbeSettings& s = probe_.settings();
            log(acmod::printf_string("ac: mod %s (SDK, ABI %u): no QVFR yet, the game renders as without Sim-QVFR; probe %s "
                                     "(ac_probe_frames %u, ac_probe_every %u)",
                                     kVersion, SQVFR_ABI_VERSION, s.on ? "on" : "off", s.frames, s.every));
        });
    }
    void views_offered(uint32_t width, uint32_t height) override {
        safely(host_, "views_offered", [&] { probe_.offered(width, height); });
    }
    void d3d11_session(void* device) override {
        safely(host_, "d3d11_session", [&] {
            configure();
            probe_.session_start(device);
        });
    }
    void session_destroyed() override {
        safely(host_, "session_destroyed", [&] { probe_.session_end(); });
    }
    void frame_end() override {
        safely(host_, "frame_end", [&] { probe_.frame_end(); });
    }

private:
    // The settings, once: at xrCreateInstance (the launch's ini known by then), or at the first entry needing them.
    void configure() {
        if (configured_)
            return;
        configured_ = true;
        probe_.configure(read_settings());
    }
    acmod::ProbeSettings read_settings() const {
        int on = -1;
        std::string v;
        if (sqvfr::setting(host_, "ac_probe", v) && (v == "1" || v == "0"))
            on = v == "1";
        return acmod::probe_settings(on, sqvfr::setting_int(host_, "ac_probe_frames", -1),
                                     sqvfr::setting_int(host_, "ac_probe_every", -1));
    }
    void log(const std::string& line) const {
        if (host_ && host_->log)
            host_->log(SQVFR_LOG_INFO, line.c_str());
    }

    const SqvfrHost* host_;
    acmod::Probe probe_;
    bool configured_ = false;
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
