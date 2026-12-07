// What texture widening (texture_widen.h) leaves on a widened texture, and the one way the core's code reads a game
// texture's real size. Header-only, no dependency beyond D3D11: the engine pieces a game mod builds into itself
// (d3d11_copy_guard, the depth probe, the capture) read it too.
#pragma once

#include <d3d11.h>

#include <cstdint>

namespace simqvfr::widen {

// On a widened texture: its record (no reference to anything). {b1f04d6e-2c7a-4e93-9d15-6a83c0e2f417}
inline constexpr GUID kWidenedGuid = {0xb1f04d6e, 0x2c7a, 0x4e93, {0x9d, 0x15, 0x6a, 0x83, 0xc0, 0xe2, 0xf4, 0x17}};

struct WidenedRecord {
    uint32_t askedWidth, askedHeight, width, height, format, samples;
    int32_t reportAsked;  // its GetDesc answers the asked size
};

// The record of `object` (any interface of a D3D11 resource), or false.
inline bool widened_record(ID3D11DeviceChild* object, WidenedRecord& r) {
    UINT size = sizeof(r);
    return object && SUCCEEDED(object->GetPrivateData(kWidenedGuid, &size, &r)) && size == sizeof(r);
}

// The texture's desc with its real size: a widened texture's GetDesc may answer the size the game asked for.
inline void real_texture_desc(ID3D11Texture2D* texture, D3D11_TEXTURE2D_DESC& desc) {
    desc = {};
    if (!texture)
        return;
    texture->GetDesc(&desc);
    WidenedRecord r;
    if (widened_record(texture, r)) {
        desc.Width = r.width;
        desc.Height = r.height;
    }
}

}  // namespace simqvfr::widen
