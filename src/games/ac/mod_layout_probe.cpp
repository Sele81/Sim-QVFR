// Assetto Corsa's mod: the input-layout probe (mod_layout_probe.h). Built with the SDK alone.
#include "mod_layout_probe.h"

#include <windows.h>

#include "mod_multi_view.hpp"

namespace acmod {

namespace {

template <class T> void drop(T*& p) {
    if (p)
        p->Release();
    p = nullptr;
}

constexpr UINT kVbSlots = D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT;  // 32
constexpr UINT kMaxStride = 2048;                                    // D3D11's stream-output limit a vertex

}  // namespace

bool LayoutProbe::tools(ID3D11Device* device) {
    if (toolsTried_)
        return toolsOk_;
    toolsTried_ = true;
    if (!device)
        return false;
    std::vector<uint32_t> words(kLayoutProbeBytes / 4);
    for (uint32_t j = 0; j < words.size(); ++j)
        words[j] = layout_probe_word(j);
    D3D11_BUFFER_DESC bd = {kLayoutProbeBytes, D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA init = {words.data(), 0, 0};
    if (FAILED(device->CreateBuffer(&bd, &init, &pattern_)) || !pattern_)
        return false;
    for (Slot& s : slots_) {
        D3D11_BUFFER_DESC so = {3 * kMaxStride, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0};
        D3D11_BUFFER_DESC st = {3 * kMaxStride, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
        D3D11_QUERY_DESC qd = {D3D11_QUERY_SO_STATISTICS_STREAM0, 0};
        if (FAILED(device->CreateBuffer(&so, nullptr, &s.so)) || FAILED(device->CreateBuffer(&st, nullptr, &s.staging)) ||
            FAILED(device->CreateQuery(&qd, &s.query)))
            return false;
    }
    toolsOk_ = true;
    return true;
}

void LayoutProbe::release() {
    for (Slot& s : slots_) {
        drop(s.so);
        drop(s.staging);
        drop(s.query);
        s = Slot();
    }
    drop(pattern_);
    toolsTried_ = toolsOk_ = false;
    entries_.clear();
    news_.clear();
    counts_ = Counts();
}

void LayoutProbe::finish(size_t entry, Kind kind) {
    if (entry >= entries_.size())
        return;
    Entry& e = entries_[entry];
    e.kind = kind;
    switch (kind) {
        case Kind::PerVertex: ++(e.stride ? counts_.perVertex : counts_.readsNothing); break;
        case Kind::PerInstance: ++counts_.perInstance; break;
        case Kind::NoEcho: ++counts_.noEcho; break;
        case Kind::Failed: ++counts_.failed; break;
        default: break;
    }
    if (news_.size() < 64)
        news_.push_back({e.vs, e.layout, kind, e.stride});
}

LayoutProbe::Kind LayoutProbe::check(ID3D11DeviceContext* context, ID3D11InputLayout* layout, ID3D11VertexShader* vs,
                                     uint64_t vsKey) {
    if (!context || !layout || !vs)
        return Kind::Unknown;
    size_t at = entries_.size();
    for (size_t i = 0; i < entries_.size(); ++i)
        if (entries_[i].layout == layout && entries_[i].vs == vsKey) {
            if (entries_[i].kind != Kind::Unknown)
                return entries_[i].kind;
            at = i;
            break;
        }
    if (at == entries_.size()) {
        if (entries_.size() >= kMaxEntries)
            return Kind::Unknown;
        Entry e;
        e.layout = layout;
        e.vs = vsKey;
        entries_.push_back(e);
    }
    // What the core attached to the shader: its echo's stride (0: it reads nothing from its layout), the echo and its
    // stream-output shader.
    UINT stride = 0, size = sizeof(stride);
    if (FAILED(vs->GetPrivateData(sqvfr::kMultiViewInputEchoStride, &size, &stride)) || size != sizeof(stride)) {
        finish(at, Kind::NoEcho);
        return Kind::NoEcho;
    }
    entries_[at].stride = stride;
    if (!stride) {
        finish(at, Kind::PerVertex);
        return Kind::PerVertex;
    }
    if (stride > kMaxStride) {
        finish(at, Kind::NoEcho);
        return Kind::NoEcho;
    }
    Slot* slot = nullptr;
    for (Slot& s : slots_)
        if (!s.busy) {
            slot = &s;
            break;
        }
    if (!slot)
        return Kind::Unknown;  // (every slot in flight: probed at a later draw)
    ID3D11Device* device = nullptr;
    context->GetDevice(&device);
    const bool ok = tools(device);
    drop(device);
    if (!ok)
        return Kind::Unknown;
    ID3D11VertexShader* echo = nullptr;
    ID3D11GeometryShader* so = nullptr;
    IUnknown* u = nullptr;
    size = sizeof(u);
    if (SUCCEEDED(vs->GetPrivateData(sqvfr::kMultiViewInputEcho, &size, &u)) && u) {
        u->QueryInterface(__uuidof(ID3D11VertexShader), reinterpret_cast<void**>(&echo));
        u->Release();
    }
    u = nullptr;
    size = sizeof(u);
    if (SUCCEEDED(vs->GetPrivateData(sqvfr::kMultiViewInputEchoStreamOut, &size, &u)) && u) {
        u->QueryInterface(__uuidof(ID3D11GeometryShader), reinterpret_cast<void**>(&so));
        u->Release();
    }
    if (!echo || !so) {
        drop(echo);
        drop(so);
        finish(at, Kind::NoEcho);
        return Kind::NoEcho;
    }
    // The game's state this touches: stream-output targets (none bound by a draw W1 doubles; anything bound: no probe
    // now), the geometry shader (none), the vertex shader, the vertex buffers, the topology. The layout is the game's.
    ID3D11Buffer* soTargets[D3D11_SO_BUFFER_SLOT_COUNT] = {};
    context->SOGetTargets(D3D11_SO_BUFFER_SLOT_COUNT, soTargets);
    bool soBound = false;
    for (ID3D11Buffer*& b : soTargets) {
        soBound = soBound || b;
        drop(b);
    }
    ID3D11GeometryShader* gameGs = nullptr;
    context->GSGetShader(&gameGs, nullptr, nullptr);
    const bool gsBound = gameGs != nullptr;
    drop(gameGs);
    if (soBound || gsBound) {
        drop(echo);
        drop(so);
        return Kind::Unknown;
    }
    ID3D11VertexShader* gameVs = nullptr;
    ID3D11ClassInstance* vsInstances[256] = {};
    UINT vsInstanceCount = 256;
    context->VSGetShader(&gameVs, vsInstances, &vsInstanceCount);
    ID3D11Buffer* vbs[kVbSlots] = {};
    UINT strides[kVbSlots] = {}, offsets[kVbSlots] = {};
    context->IAGetVertexBuffers(0, kVbSlots, vbs, strides, offsets);
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    context->IAGetPrimitiveTopology(&topology);

    ID3D11Buffer* pattern[kVbSlots];
    UINT pStrides[kVbSlots], pOffsets[kVbSlots];
    for (UINT i = 0; i < kVbSlots; ++i) {
        pattern[i] = pattern_;
        pStrides[i] = kLayoutProbeStep;
        pOffsets[i] = 0;
    }
    context->IASetVertexBuffers(0, kVbSlots, pattern, pStrides, pOffsets);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    context->VSSetShader(echo, nullptr, 0);
    context->GSSetShader(so, nullptr, 0);
    const UINT zero = 0;
    context->SOSetTargets(1, &slot->so, &zero);
    context->Begin(slot->query);
    context->DrawInstanced(1, 1, 0, 0);
    context->DrawInstanced(1, 1, 0, 1);
    context->DrawInstanced(1, 1, 0, kLayoutProbeFar);
    context->End(slot->query);
    ID3D11Buffer* none = nullptr;
    context->SOSetTargets(1, &none, &zero);
    context->GSSetShader(nullptr, nullptr, 0);
    context->VSSetShader(gameVs, vsInstances, vsInstanceCount);
    context->IASetVertexBuffers(0, kVbSlots, vbs, strides, offsets);
    context->IASetPrimitiveTopology(topology);
    context->CopyResource(slot->staging, slot->so);
    drop(gameVs);
    for (UINT i = 0; i < vsInstanceCount && i < 256; ++i)
        drop(vsInstances[i]);
    for (ID3D11Buffer*& b : vbs)
        drop(b);
    drop(echo);
    drop(so);
    slot->busy = true;
    slot->entry = at;
    slot->stride = stride;
    entries_[at].kind = Kind::Pending;
    ++counts_.probes;
    return Kind::Pending;
}

void LayoutProbe::poll(ID3D11DeviceContext* context) {
    if (!context)
        return;
    for (Slot& s : slots_) {
        if (!s.busy)
            continue;
        D3D11_QUERY_DATA_SO_STATISTICS stats = {};
        const HRESULT q = context->GetData(s.query, &stats, sizeof(stats), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (q != S_OK)
            continue;  // (not back yet)
        D3D11_MAPPED_SUBRESOURCE m = {};
        const HRESULT h = context->Map(s.staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (h == DXGI_ERROR_WAS_STILL_DRAWING)
            continue;
        Kind kind = Kind::Failed;
        if (SUCCEEDED(h) && m.pData) {
            if (stats.NumPrimitivesWritten == 3)
                kind = layout_probe_verdict(static_cast<const uint8_t*>(m.pData), s.stride) ? Kind::PerInstance
                                                                                             : Kind::PerVertex;
            context->Unmap(s.staging, 0);
        }
        finish(s.entry, kind);
        s.busy = false;
    }
}

}  // namespace acmod
