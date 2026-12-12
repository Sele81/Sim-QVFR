// A game's shaders against the multi-view twins at a chosen remap slot: not in the suite (no _test suffix; it reads a
// game's own shaders, kept local and never in the repository).
//   sim_qvfr_tests multi_view_census_check <folder of VS_*.dxbc> [<folder of PS_*.dxbc>] [vertex slot, 8] [pixel slot, 9]
// For each vertex shader: the constant buffer slots 13 and the chosen one declared, its NVIDIA twin (add_second_view) and
// instanced twin (add_instanced_view) at the chosen slot, each created on WARP, or why not; and its twins at the
// default slot byte-identical to the service's (multi_view_shaders.h mvr_twin_code). For each pixel shader: whether it
// reads SV_Position, its pixel-position twin (add_pixel_position_remap) at the chosen pixel slot, created on WARP, or why
// not, and the slots 8 and 9 declared; and the pixel shaders that ask a multisampled texture its size ("MS dims", which
// read a widened texture's real size) with their MS-dims twin (add_ms_dims) at the pixel slot, created on WARP, or why
// not. Markdown on stdout; a folder that isn't there is skipped with a line saying so.
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "engine/dxbc_patch.h"
#include "engine/multi_view_shaders.h"

using Microsoft::WRL::ComPtr;
namespace dxbc = simqvfr::dxbc;
namespace fs = std::filesystem;

namespace {

std::vector<std::pair<std::string, std::vector<uint8_t>>> read_folder(const char* folder, const char* prefix) {
    std::vector<std::pair<std::string, std::vector<uint8_t>>> out;
    std::error_code ec;
    if (!folder || !fs::is_directory(folder, ec))
        return out;
    for (const auto& entry : fs::directory_iterator(folder, ec)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind(prefix, 0) != 0 || entry.path().extension() != ".dxbc")
            continue;
        std::ifstream in(entry.path(), std::ios::binary);
        out.push_back({name, std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {})});
    }
    return out;
}

const char* yes(bool v) { return v ? "yes" : "no"; }

}  // namespace

int SIM_QVFR_TEST_MAIN(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: multi_view_census_check <VS folder> [<PS folder>] [vertex slot] [pixel slot]\n");
        return 0;
    }
    const uint32_t vsSlot = argc > 3 ? static_cast<uint32_t>(std::atoi(argv[3])) : 8u;
    const uint32_t psSlot = argc > 4 ? static_cast<uint32_t>(std::atoi(argv[4])) : 9u;
    ComPtr<ID3D11Device> device;
    D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);

    const auto vs = read_folder(argv[1], "VS_");
    if (vs.empty()) {
        std::printf("No VS_*.dxbc in %s: vertex shaders skipped.\n\n", argv[1]);
    } else {
        std::printf("## Vertex shaders (%zu): twins at slot %u\n\n", vs.size(), vsSlot);
        std::printf("| Shader | Bytes | cb13 | cb%u | NVIDIA twin @%u | Instanced twin @%u | Refusal |\n", vsSlot, vsSlot,
                    vsSlot);
        std::printf("| --- | ---: | --- | --- | --- | --- | --- |\n");
        int nvidia = 0, instanced = 0, identical = 0, defaults = 0;
        std::map<std::string, int> why;
        for (const auto& [name, code] : vs) {
            dxbc::SecondViewOptions so;
            so.cbSlot = vsSlot;
            dxbc::InstancedViewOptions io;
            io.cbSlot = vsSlot;
            const dxbc::SecondView sv = dxbc::add_second_view(code.data(), code.size(), so);
            const dxbc::InstancedView iv = dxbc::add_instanced_view(code.data(), code.size(), io);
            ComPtr<ID3D11VertexShader> a, b;
            const bool svMade = !sv.bytecode.empty() && device &&
                                SUCCEEDED(device->CreateVertexShader(sv.bytecode.data(), sv.bytecode.size(), nullptr, &a));
            const bool ivMade = !iv.bytecode.empty() && device &&
                                SUCCEEDED(device->CreateVertexShader(iv.bytecode.data(), iv.bytecode.size(), nullptr, &b));
            nvidia += svMade;
            instanced += ivMade;
            std::string refusal;
            if (sv.bytecode.empty())
                refusal = "NVIDIA: " + sv.error;
            else if (!svMade)
                refusal = "NVIDIA: D3D11 refused the twin";
            if (iv.bytecode.empty())
                refusal += (refusal.empty() ? "" : "; ") + std::string("instanced: ") + iv.error;
            else if (!ivMade)
                refusal += (refusal.empty() ? "" : "; ") + std::string("instanced: D3D11 refused the twin");
            if (!svMade || !ivMade)
                ++why[refusal];
            // The service's twins at the default slot (this process never sets the slots): the converters' defaults.
            for (const auto kind : {simqvfr::mvs::MvrTwinKind::nvidia, simqvfr::mvs::MvrTwinKind::instanced}) {
                const std::vector<uint8_t> service = simqvfr::mvs::mvr_twin_code(code.data(), code.size(), kind);
                const std::vector<uint8_t> plain = kind == simqvfr::mvs::MvrTwinKind::nvidia
                                                       ? dxbc::add_second_view(code.data(), code.size()).bytecode
                                                       : dxbc::add_instanced_view(code.data(), code.size()).bytecode;
                ++defaults;
                identical += service == plain;
            }
            std::printf("| %s | %zu | %s | %s | %s | %s | %s |\n", name.c_str(), code.size(),
                        yes(dxbc::constant_buffer_vectors(code.data(), code.size(), 13) > 0),
                        yes(dxbc::constant_buffer_vectors(code.data(), code.size(), vsSlot) > 0), yes(svMade), yes(ivMade),
                        refusal.c_str());
        }
        std::printf("\n%d of %zu convert to an NVIDIA twin at slot %u and %d to an instanced twin (each created on WARP).\n",
                    nvidia, vs.size(), vsSlot, instanced);
        for (const auto& [reason, n] : why)
            std::printf("- %d: %s\n", n, reason.c_str());
        std::printf("\nAt the default slot (13) the service's twins are byte-identical to the converters' default ones for "
                    "%d of %d.\n\n", identical, defaults);
    }

    const auto ps = read_folder(argc > 2 ? argv[2] : nullptr, "PS_");
    if (argc > 2 && ps.empty()) {
        std::printf("No PS_*.dxbc in %s: pixel shaders skipped.\n", argv[2]);
    } else if (!ps.empty()) {
        std::printf("## Pixel shaders (%zu): pixel-position twins at slot %u\n\n", ps.size(), psSlot);
        std::printf("| Shader | Bytes | Reads SV_Position | cb8 | cb9 | Twin @%u | SV_Position reads | Refusal |\n", psSlot);
        std::printf("| --- | ---: | --- | --- | --- | --- | ---: | --- |\n");
        int readers = 0, twinned = 0;
        std::map<std::string, int> why;
        for (const auto& [name, code] : ps) {
            dxbc::PixelPositionRemapOptions o;
            o.cbSlot = psSlot;
            const dxbc::PixelPositionRemap r = dxbc::add_pixel_position_remap(code.data(), code.size(), o);
            const bool notReading = r.error == "no SV_Position input" || r.error == "SV_Position not read";
            ComPtr<ID3D11PixelShader> t;
            const bool made = !r.bytecode.empty() && device &&
                              SUCCEEDED(device->CreatePixelShader(r.bytecode.data(), r.bytecode.size(), nullptr, &t));
            readers += !notReading;
            twinned += made;
            std::string refusal = notReading ? "" : !r.bytecode.empty() && !made ? "D3D11 refused the twin" : r.error;
            if (!refusal.empty())
                ++why[refusal];
            std::printf("| %s | %zu | %s | %s | %s | %s | %d | %s |\n", name.c_str(), code.size(),
                        notReading ? "no" : "yes", yes(dxbc::constant_buffer_vectors(code.data(), code.size(), 8) > 0),
                        yes(dxbc::constant_buffer_vectors(code.data(), code.size(), 9) > 0), yes(made), r.reads,
                        refusal.c_str());
        }
        std::printf("\n%d of %zu read SV_Position; %d converted to a pixel-position twin at slot %u (created on WARP).\n",
                    readers, ps.size(), twinned, psSlot);
        for (const auto& [reason, n] : why)
            std::printf("- %d: %s\n", n, reason.c_str());
        // "MS dims": the shaders that ask a multisampled texture its size (resinfo on a Texture2DMS / MSArray), which
        // read a widened texture's real size (engine/texture_widen.h): their MS-dims twin (dxbc::add_ms_dims) at the
        // pixel slot, created on WARP, or why not.
        std::printf("\n## Pixel shaders asking a multisampled texture its size (\"MS dims\"): MS-dims twins at slot %u\n\n",
                    psSlot);
        std::printf("| Shader | Bytes | resinfo on MS | Texture registers | Also reads SV_Position | Twin @%u | Refusal |\n",
                    psSlot);
        std::printf("| --- | ---: | ---: | --- | --- | --- | --- |\n");
        int msShaders = 0, msTwinned = 0;
        for (const auto& [name, code] : ps) {
            dxbc::MsDimsOptions o;
            o.cbSlot = psSlot;
            const dxbc::MsDims m = dxbc::add_ms_dims(code.data(), code.size(), o);
            if (!m.reads)
                continue;
            ++msShaders;
            ComPtr<ID3D11PixelShader> t;
            const bool made = !m.bytecode.empty() && device &&
                              SUCCEEDED(device->CreatePixelShader(m.bytecode.data(), m.bytecode.size(), nullptr, &t));
            msTwinned += made;
            std::string regs;
            for (uint32_t reg = 0; reg < 128; ++reg)
                if ((m.registers[reg / 32] >> (reg % 32)) & 1)
                    regs += (regs.empty() ? "t" : ", t") + std::to_string(reg);
            const dxbc::PixelPositionRemap pr = dxbc::add_pixel_position_remap(code.data(), code.size());
            const bool position = !(pr.error == "no SV_Position input" || pr.error == "SV_Position not read");
            std::printf("| %s | %zu | %d | %s | %s | %s | %s |\n", name.c_str(), code.size(), m.reads, regs.c_str(),
                        yes(position), yes(made),
                        made ? "" : m.bytecode.empty() ? m.error.c_str() : "D3D11 refused the twin");
        }
        std::printf("\n%d of %zu pixel shaders ask a multisampled texture its size; %d converted to an MS-dims twin at "
                    "slot %u (created on WARP).\n",
                    msShaders, ps.size(), msTwinned, psSlot);
    }
    return 0;
}
