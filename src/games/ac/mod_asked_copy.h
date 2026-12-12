// Assetto Corsa's mod: asked-size copies of widened multisampled textures, for the game's shaders the core never saw made
// (built with the SDK alone; Direct3D 11 only).
//
// Why: W0's widened eye targets are read by the game's own shaders. One the core's multi-view service saw made carries
// its marks and, when it asks the texture its size, its MS-dims twin (mod_w0.h swaps that in). One made BEFORE the service
// adopted the game's device (Assetto Corsa's start-up shaders: its device is made before the layer loads) carries no mark
// and its bytecode can't be had, so it can't be twinned: asked its size, the texture answers the widened one, and a
// reader that scales a coordinate by it reads the eye squeezed into the left part (the soft particles' mid-scene depth
// copy, session-20261207-111436 pass 87: a hard edge at 2595/4435 of the picture). For such a reader the mod changes
// WHAT it reads instead of how: an exact copy of the texture's asked-size part (0,0 askedW x askedH, every sample) in a
// texture of the mod's own made at the asked size, bound in the game's slot for that draw.
//
// The copy is drawn, per sample (CopySubresourceRegion can't take a box on a multisampled texture): a full-screen
// triangle whose pixel shader runs at sample frequency (SV_SampleIndex) and loads that sample from the game's own view.
// Colour (any float, unorm or snorm view): written to a render target of the copy. Depth (a depth-stencil texture read
// through its depth plane, e.g. R32_FLOAT of R32_TYPELESS): written as SV_Depth through a depth-stencil view of the
// copy, depth test ALWAYS. A stencil-plane view, an integer view or an array view isn't copied (skipped, said).
// It is recorded on a deferred context and executed with RestoreContextState: the game's immediate context is exactly
// as it was afterwards, and our calls (made inside the core's observers) aren't observed.
//
// Freshness: a copy stays valid until its source is written; the owner says when (written(): the source bound as a
// target and drawn into, cleared, resolved into; all_written() at each frame's start). Lifetime: a copy is made at its
// first need per (source, view format), let go at release() (each session's end) or when another texture sits at its
// source's address (a stamp of the mod's own in the source's private data, compared at each use: no reference on the
// game's texture is ever held).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Resource;
struct ID3D11Texture2D;
struct ID3D11ShaderResourceView;
struct ID3D11RenderTargetView;
struct ID3D11DepthStencilView;
struct ID3D11DepthStencilState;
struct ID3D11VertexShader;
struct ID3D11PixelShader;
struct ID3D11Query;
struct ID3D11Buffer;

namespace acmod {

class AskedCopies {
public:
    AskedCopies() = default;
    AskedCopies(const AskedCopies&) = delete;
    AskedCopies& operator=(const AskedCopies&) = delete;
    ~AskedCopies() { release(); }

    // The device the copies are made on (the session's; AddRef'd by the caller for as long as this is used). Changing
    // it lets everything go.
    void set_device(ID3D11Device* device);

    enum class Outcome { Copied, Reused, Skipped };
    // For one draw: the asked-size copy of the widened multisampled texture `gameSrv` views (`askedW` x `askedH` its
    // asked size), made or refreshed now on `context` (the game's immediate context, its state restored exactly), its
    // shader-resource view (the game's view's description) returned with a reference: bind it in the game's slot for the
    // draw. Null when it can't (`why` says: a stencil-plane, integer or array view, a format D3D11 refuses...).
    // `stretchW` x `stretchH` (0: none): the STRETCHED copy instead, for a reader the game feeds the texture's real size
    // (ac_depth_copy_fix): a texture of that size (the widened texture's real one) holding the eye's part 0,0 askedW x
    // askedH stretched over all of it, per sample, nearest: its pixel x reads the eye's floor((x + 0.5) * askedW /
    // stretchW) (y alike). A reader that takes floor(u * stretchW) at u = (i + 0.5) / askedW (a full-screen pass over the
    // eye) then reads the eye's pixel i exactly: (floor((i + 0.5) R) + 0.5) / R lies within (i + 0.5) +- 0.5 / R, inside
    // (i, i + 1) for any R = stretchW / askedW >= 1.
    ID3D11ShaderResourceView* get(ID3D11DeviceContext* context, ID3D11ShaderResourceView* gameSrv, uint32_t askedW,
                                  uint32_t askedH, Outcome& outcome, std::string& why, uint32_t stretchW = 0,
                                  uint32_t stretchH = 0);
    // A copy or a resolve of the game's own between a widened texture and one of the asked size (W0's copy handling:
    // D3D11 drops a CopyResource / ResolveSubresource between textures of different sizes). copy_part: the part 0,0
    // `w` x `h` of the multisampled `src`, every sample, drawn into the same part of `dst` (the same sample count; `dst`
    // drawn as a render target, or, a depth-stencil texture, through SV_Depth with the depth test ALWAYS: its stencil
    // plane isn't written). resolve_part: ResolveSubresource's work on that part: the samples of `src` (subresource
    // `srcSub`, a single-layer multisampled texture) averaged into `dst`'s subresource `dstSub` (single-sampled, mip 0;
    // `format` both views', as ResolveSubresource's). Each recorded on the deferred context and executed restoring the
    // game's state; the views made for the call and let go after it. False with `why` (a source no shader can read, a
    // destination that can't be drawn into: "bind 0x..", a format pair it doesn't handle).
    bool copy_part(ID3D11DeviceContext* context, ID3D11Resource* dst, ID3D11Resource* src, uint32_t w, uint32_t h,
                   std::string& why);
    bool resolve_part(ID3D11DeviceContext* context, ID3D11Resource* dst, uint32_t dstSub, ID3D11Resource* src,
                      uint32_t srcSub, uint32_t format, uint32_t w, uint32_t h, std::string& why);

    // The source texture (any interface pointer of it, compared only) was written: its copies are stale.
    void written(const void* resource);
    void all_written();
    bool empty() const { return copies_.empty(); }
    // Whether `resource` is the source of a copy (compared only).
    bool tracks(const void* resource) const;
    // Everything let go (the copies, the shaders, the deferred context, the queries). The device too.
    void release();

    // The next copy is timed on the GPU (a timestamp pair around it); collected by poll().
    void time_next() { timeNext_ = true; }
    // Takes the GPU timings that came back (never waits): the last one, and the last of a depth copy and of a colour
    // copy (negative: none yet).
    void poll(ID3D11DeviceContext* context);
    double last_gpu_ms() const { return gpuMs_; }
    double last_gpu_ms(bool depth) const { return depth ? gpuMsDepth_ : gpuMsColour_; }
    uint64_t gpu_timings() const { return gpuTimings_; }
    // The last copy's CPU time to issue (record, execute).
    double last_issue_ms() const { return issueMs_; }

private:
    struct Copy {
        const void* source = nullptr;  // compared only (no reference)
        uint64_t stamp = 0;            // the mod's stamp on the source (private data)
        uint32_t viewFormat = 0;       // the game's view's DXGI_FORMAT
        uint32_t width = 0, height = 0, samples = 0;
        uint32_t askedW = 0, askedH = 0;  // the eye's part (a stretched copy's source part)
        bool stretched = false;
        bool depth = false;
        bool dirty = true;
        ID3D11Texture2D* texture = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11DepthStencilView* dsv = nullptr;
    };
    struct Timing {
        bool depth = false;
        ID3D11Query* disjoint = nullptr;
        ID3D11Query* begin = nullptr;
        ID3D11Query* end = nullptr;
    };
    bool tools(std::string& why);
    bool make(Copy& c, ID3D11Resource* source, ID3D11ShaderResourceView* gameSrv, uint32_t width, uint32_t height,
              std::string& why);
    bool draw(ID3D11DeviceContext* context, Copy& c, ID3D11ShaderResourceView* gameSrv);
    // One full-screen pass of `ps` reading `srv` into `rtv` or `dsv` over 0,0 w x h, executed restoring the game's state.
    bool pass(ID3D11DeviceContext* context, ID3D11PixelShader* ps, ID3D11ShaderResourceView* srv,
              ID3D11RenderTargetView* rtv, ID3D11DepthStencilView* dsv, uint32_t w, uint32_t h);
    static void free(Copy& c);

    ID3D11Device* device_ = nullptr;  // not referenced (the owner's)
    bool toolsTried_ = false, toolsOk_ = false;
    std::string toolsWhy_;
    ID3D11DeviceContext* deferred_ = nullptr;
    ID3D11VertexShader* vs_ = nullptr;
    ID3D11PixelShader* colourPs_ = nullptr;
    ID3D11PixelShader* depthPs_ = nullptr;
    ID3D11PixelShader* averagePs_ = nullptr;  // resolve_part's
    ID3D11PixelShader* stretchColourPs_ = nullptr;  // the stretched copies' (their scale in stretchCb_)
    ID3D11PixelShader* stretchDepthPs_ = nullptr;
    ID3D11Buffer* stretchCb_ = nullptr;
    ID3D11DepthStencilState* depthAlways_ = nullptr;
    std::vector<Copy> copies_;
    uint64_t nextStamp_ = 1;
    bool timeNext_ = false;
    std::vector<Timing> timings_;
    double gpuMs_ = -1, gpuMsDepth_ = -1, gpuMsColour_ = -1, issueMs_ = 0;
    uint64_t gpuTimings_ = 0;
};

}  // namespace acmod
