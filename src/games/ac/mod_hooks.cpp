// Assetto Corsa's mod: the observers (mod_hooks.h).
#include "mod_hooks.h"

#include <d3d11.h>

#include <atomic>

#include "mod_cut.h"
#include "mod_probe.h"

namespace acmod {

namespace {

std::atomic<Cut*> g_cut{nullptr};
std::atomic<Probe*> g_probe{nullptr};
std::atomic<bool> g_installed{false};

template <class F> void to_cut(const char* where, F&& f) {
    Cut* c = g_cut.load(std::memory_order_acquire);
    if (!c)
        return;
    try {
        f(*c);
    } catch (...) {
        g_cut.store(nullptr);
        c->fault(where);
    }
}
template <class F> void to_probe(const char* where, F&& f) {
    Probe* p = g_probe.load(std::memory_order_acquire);
    if (!p)
        return;
    try {
        f(*p);
    } catch (...) {
        g_probe.store(nullptr);
        p->fault(where);
    }
}

void t_targets(void* c, uint32_t n, void* const* rtvs, void* dsv) {
    to_cut("targets", [&](Cut& x) { x.on_targets(c, n, rtvs, dsv); });
    to_probe("targets", [&](Probe& p) { p.on_targets(c, n, rtvs, dsv); });
}
void t_draw(void* c, int32_t, uint32_t, uint32_t) {
    to_cut("draw", [&](Cut& x) { x.on_draw(c); });
}
void t_draw_call_after(void* c, const SqvfrDrawCall* call) {
    to_probe("draw", [&](Probe& p) { p.on_draw(c, call); });
}
// The probe reads the cut's decisions (its pass notes, its frame's eyes): the cut's frame moves on first, at any call.
void cut_first(void* c) {
    if (g_probe.load(std::memory_order_acquire))
        to_cut("sync", [&](Cut& x) { x.sync(c); });
}
int32_t t_viewports(void* c, uint32_t count, const void* in, void* out) {
    bool changed = false;
    to_cut("viewports", [&](Cut& x) { changed = x.on_viewports(c, count, in, out); });
    return changed ? 1 : 0;
}
int32_t t_scissors(void* c, uint32_t count, const void* in, void* out) {
    bool changed = false;
    to_cut("scissors", [&](Cut& x) { changed = x.on_scissors(c, count, in, out); });
    return changed ? 1 : 0;
}
void t_unmap(void* c, void* resource, uint32_t) {
    cut_first(c);
    to_probe("unmap", [&](Probe& p) { p.on_unmap(c, resource); });
}
void t_update(void* c, void* resource, uint32_t, const void*, const void*, uint32_t, uint32_t) {
    cut_first(c);
    to_probe("update", [&](Probe& p) { p.on_update(c, resource); });
}
void t_resolve(void* c, void*, uint32_t, void* src, uint32_t, uint32_t) {
    cut_first(c);
    to_probe("resolve", [&](Probe& p) { p.on_resolve(c, src); });
}
void t_bind(void* c, int32_t entry, uint32_t start, uint32_t count, void* const* items, const uint32_t*, const uint32_t*) {
    if (entry == SQVFR_D3D11_CLEAR_STATE)
        to_cut("bind", [&](Cut& x) { x.on_clear_state(c); });
    else
        cut_first(c);
    to_probe("bind", [&](Probe& p) { p.on_bind(c, entry, start, count, items); });
}
void t_clear_target(void* c, void* rtv, const float*) {
    cut_first(c);
    to_probe("clear_target", [&](Probe& p) { p.on_clear(c, rtv, false); });
}
void t_clear_depth(void* c, void* dsv, uint32_t flags, float, uint32_t) {
    to_cut("clear_depth", [&](Cut& x) { x.on_clear_depth(c, dsv, flags); });
    if (flags & D3D11_CLEAR_DEPTH)
        to_probe("clear_depth", [&](Probe& p) { p.on_clear(c, dsv, true); });
}

constexpr uint32_t bit(int entry) { return 1u << entry; }

}  // namespace

uint32_t hooks_wanted(bool cut, bool probe) {
    uint32_t w = 0;
    if (cut)
        w |= bit(SQVFR_D3D11_OM_SET_RENDER_TARGETS) | bit(SQVFR_D3D11_OM_SET_RENDER_TARGETS_AND_UAVS) |
             bit(SQVFR_D3D11_DRAW_INDEXED) | bit(SQVFR_D3D11_DRAW) | bit(SQVFR_D3D11_DRAW_INDEXED_INSTANCED) |
             bit(SQVFR_D3D11_DRAW_INSTANCED) | bit(SQVFR_D3D11_DRAW_INDEXED_INSTANCED_INDIRECT) |
             bit(SQVFR_D3D11_DRAW_INSTANCED_INDIRECT) | bit(SQVFR_D3D11_DRAW_AUTO) | bit(SQVFR_D3D11_RS_SET_VIEWPORTS) |
             bit(SQVFR_D3D11_RS_SET_SCISSOR_RECTS) | bit(SQVFR_D3D11_CLEAR_DEPTH_STENCIL_VIEW) |
             bit(SQVFR_D3D11_CLEAR_STATE);
    if (probe)
        w |= bit(SQVFR_D3D11_OM_SET_RENDER_TARGETS) | bit(SQVFR_D3D11_OM_SET_RENDER_TARGETS_AND_UAVS) |
             bit(SQVFR_D3D11_DRAW_INDEXED) | bit(SQVFR_D3D11_DRAW) | bit(SQVFR_D3D11_DRAW_INDEXED_INSTANCED) |
             bit(SQVFR_D3D11_DRAW_INSTANCED) | bit(SQVFR_D3D11_DRAW_INDEXED_INSTANCED_INDIRECT) |
             bit(SQVFR_D3D11_DRAW_INSTANCED_INDIRECT) | bit(SQVFR_D3D11_DRAW_AUTO) | bit(SQVFR_D3D11_UNMAP) |
             bit(SQVFR_D3D11_UPDATE_SUBRESOURCE) | bit(SQVFR_D3D11_RESOLVE_SUBRESOURCE) |
             bit(SQVFR_D3D11_VS_SET_CONSTANT_BUFFERS) | bit(SQVFR_D3D11_VS_SET_CONSTANT_BUFFERS1) |
             bit(SQVFR_D3D11_CLEAR_STATE) | bit(SQVFR_D3D11_CLEAR_RENDER_TARGET_VIEW) |
             bit(SQVFR_D3D11_CLEAR_DEPTH_STENCIL_VIEW);
    return w;
}

bool hooks_install(const SqvfrHost* host, ID3D11DeviceContext* context, Cut* cut, Probe* probe) {
    if (!host || !context || (!cut && !probe) || g_installed.load() ||
        host->size < offsetof(SqvfrHost, d3d11_hooks_bypass) + sizeof(host->d3d11_hooks_bypass) ||
        !host->d3d11_hooks_install || !host->d3d11_hooks_uninstall)
        return false;
    g_cut.store(cut, std::memory_order_release);
    g_probe.store(probe, std::memory_order_release);
    SqvfrD3D11Observers o = {};
    o.size = sizeof(o);
    o.targets = t_targets;
    o.draw = cut ? t_draw : nullptr;
    o.viewports = cut ? t_viewports : nullptr;
    o.scissors = cut ? t_scissors : nullptr;
    o.draw_call_after = probe ? t_draw_call_after : nullptr;
    o.unmap = probe ? t_unmap : nullptr;
    o.update = probe ? t_update : nullptr;
    o.resolve = probe ? t_resolve : nullptr;
    o.bind = t_bind;
    o.clear_target = probe ? t_clear_target : nullptr;
    o.clear_depth = t_clear_depth;
    if (host->d3d11_hooks_install(context, hooks_wanted(cut != nullptr, probe != nullptr), &o) != 1) {
        g_cut.store(nullptr);
        g_probe.store(nullptr);
        return false;
    }
    g_installed.store(true);
    return true;
}

void hooks_uninstall(const SqvfrHost* host) {
    if (!g_installed.exchange(false))
        return;
    host->d3d11_hooks_uninstall();  // the observers waited out: the parts may be let go after this
    g_cut.store(nullptr);
    g_probe.store(nullptr);
}

bool hooks_installed() { return g_installed.load(); }

}  // namespace acmod
