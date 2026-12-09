// Assetto Corsa's mod: what an input layout made before the device was seen holds, measured (0.8.1). Built with the SDK
// alone (mod_multi_view.hpp's kMultiViewInputEcho*, multi_view_shaders_option(SQVFR_MVS_INPUT_ECHO, 1)).
//
// Why: Assetto Corsa makes its D3D11 device, and a few of its input layouts, before the layer loads (OpenVR ->
// OpenComposite -> OpenXR comes after). The service adopts the device at the game's first later call and marks every
// layout it sees made (kMultiViewLayoutKind); the early ones carry no mark, and D3D11 has no way to ask a layout what it
// holds (no GetDesc). Instancing draws a scene draw twice as many instances; through a layout with per-instance data the
// second instance would read the next instance's data, so W1 refused every draw through an unmarked layout (redrawn by
// W5 instead): the W5 run (session-20261208-191557) redrew 91% of instancing's scene draws for that reason alone.
//
// What is provable: whether the vertex shader bound at the draw reads per-instance data through that layout. The core's
// input echo of the shader (a vertex shader with the same input signature that writes every input it reads from the
// layout, bit for bit, streamed out) is drawn with the game's layout as bound, every vertex buffer slot bound to one
// pattern buffer (16 bytes a step), one point at StartInstanceLocation 0, 1 and 65537. Per-vertex inputs read vertex 0
// each time: the three streamed vertices are identical. An input of per-instance data with any step rate > 0 reads
// another element of the pattern at 1 or 65537 (StartInstanceLocation is added to the instance index whether or not it
// is divided by the step rate): the vertices differ. A shader that reads nothing from its layout (stride 0) needs no
// probe. The pattern's words keep every byte non-zero and every 16- and 32-bit float normal (no NaN, no denormal), so a
// per-instance input can only look per-vertex if every one of its components happens to read the same bits at all three
// offsets. Not provable this way: a layout's elements the shader doesn't read (they don't matter to the draw).
//
// The verdict is kept per (layout, vertex shader's hash) for the session: per-vertex: doubled as it is; per-instance:
// still redrawn (no twin can be made without the layout's description); until a result comes back (never waited for:
// read at a later frame's start) and when no probe is possible: redrawn, as before.
#pragma once

#include <d3d11.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace acmod {

// ---- Pure parts (the tests run them alone) ----

// The pattern's word j: two 16-bit floats, each with exponent 1..30 (normal, finite), so the 32-bit float the word reads
// as is normal too (exponent 8..247); every byte non-zero.
inline uint32_t layout_probe_word(uint32_t j) {
    uint32_t h = j * 0x9e3779b1u + 0x7f4a7c15u;
    h ^= h >> 16;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;
    const uint32_t e0 = 1 + (h % 30u), e1 = 1 + ((h >> 5) % 30u);
    uint32_t w = (h & 0x83ff83ffu) | (e0 << 10) | (e1 << 26);
    w |= 0x00010001u;  // bytes 0 and 2 non-zero (bytes 1 and 3 hold an exponent >= 1)
    return w;
}
inline constexpr uint32_t kLayoutProbeStep = 16;          // the pattern buffer's stride a slot
inline constexpr uint32_t kLayoutProbeFar = 65537;        // the third draw's StartInstanceLocation
inline constexpr uint32_t kLayoutProbeBytes = (kLayoutProbeFar + 2) * kLayoutProbeStep + 4096;  // + any element's offset

// The streamed vertices (three of `stride` bytes): 1 per-instance data read (they differ), 0 per-vertex (identical).
inline int layout_probe_verdict(const uint8_t* rows, uint32_t stride) {
    if (!rows || !stride)
        return 0;
    return std::memcmp(rows, rows + stride, stride) != 0 || std::memcmp(rows, rows + 2 * stride, stride) != 0 ? 1 : 0;
}

// ---- The probe ----

class LayoutProbe {
public:
    enum class Kind : uint8_t {
        Unknown = 0,  // not probed (no probe possible right now: retried at a later draw)
        Pending,      // probed, the result not back yet
        PerVertex,    // the shader reads no per-instance data through the layout: doubles as it is
        PerInstance,  // it does: no twin can be made, redrawn
        NoEcho,       // the shader carries no input echo (made before the device was seen, or the core has none)
        Failed        // the probe drew nothing (3 vertices streamed out wanted)
    };
    struct Counts {
        uint64_t probes = 0, readsNothing = 0, perVertex = 0, perInstance = 0, noEcho = 0, failed = 0;
    };
    struct News {  // a verdict that came back, for the log
        uint64_t vs = 0;
        const void* layout = nullptr;
        Kind kind = Kind::Unknown;
        uint32_t stride = 0;
    };

    ~LayoutProbe() { release(); }
    // The draw's verdict for its layout (made before the device was seen: no kind mark) and vertex shader (`vsKey`: its
    // hash, the service's name). Known: as kept. Else, when it can, a probe is drawn now (the game's state put back
    // exactly) and Pending returned.
    Kind check(ID3D11DeviceContext* context, ID3D11InputLayout* layout, ID3D11VertexShader* vs, uint64_t vsKey);
    // Results back on the GPU (never waits): each kept and said in news().
    void poll(ID3D11DeviceContext* context);
    void release();
    const Counts& counts() const { return counts_; }
    std::vector<News>& news() { return news_; }
    size_t known() const { return entries_.size(); }

private:
    struct Entry {
        const void* layout = nullptr;
        uint64_t vs = 0;
        Kind kind = Kind::Unknown;
        uint32_t stride = 0;
    };
    struct Slot {
        ID3D11Buffer* so = nullptr;
        ID3D11Buffer* staging = nullptr;
        ID3D11Query* query = nullptr;
        bool busy = false;
        size_t entry = 0;
        uint32_t stride = 0;
    };
    static constexpr size_t kSlots = 8, kMaxEntries = 1024;
    bool tools(ID3D11Device* device);
    void finish(size_t entry, Kind kind);

    std::vector<Entry> entries_;
    Slot slots_[kSlots];
    ID3D11Buffer* pattern_ = nullptr;
    bool toolsTried_ = false, toolsOk_ = false;
    Counts counts_;
    std::vector<News> news_;
};

}  // namespace acmod
