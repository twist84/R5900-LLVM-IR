// Native GPU execution test; no browser, SDL, display server, or game ELF.
// Uses the original wgpu-native GS compute transfer/display passes.
#include "ps2_webgpu/gs/gpu/gpu.hpp"
#include "ee_gs.h"
#include "ee_webgpu_bridge.h"
#include "ee_runtime_profile.h"

#include <algorithm>
#include <array>

#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <vector>

namespace
{
bool write_register(ee::c_ee_gs_state& gs, uint32_t reg, uint64_t value)
{
    ee::s_ee_gif_event event{};
    event.m_type = ee::e_ee_gif_event_type::packed;
    event.m_register = 0xeu;
    event.m_word0 = value;
    event.m_word1 = reg;
    const std::array<uint8_t, 16> bytes{};
    return gs.consume(&event, 1u, bytes.data(), 1u);
}

bool write_image(ee::c_ee_gs_state& gs, const uint8_t* bytes, uint32_t qwc)
{
    ee::s_ee_gif_event event{};
    event.m_type = ee::e_ee_gif_event_type::image;
    event.m_qwc = qwc;
    return gs.consume(&event, 1u, bytes, qwc);
}

bool compare_clut(ee::c_ee_webgpu_bridge& bridge, bool gpu_only = false)
{
    using namespace ps2::gs;
    gpu::write_state(std::vector<uint32_t>(kMemorySize / 4u, 0u), 1u,
                     std::vector<uint32_t>(512u, 0u));
    ee::c_ee_gs_state gs{};
    ee::c_ee_gs_state gpu_gs{};
    auto& target = gpu_only ? gpu_gs : gs;
    target.bind_committed_event_observer(&bridge,
        &ee::c_ee_webgpu_bridge::committed_gif_events);
    if (gpu_only && !gpu_gs.enable_gpu_authority(&bridge,
            &ee::c_ee_webgpu_bridge::read_vram, &ee::c_ee_webgpu_bridge::read_clut))
    {
        return false;
    }
    const auto reg = [&](uint32_t address, uint64_t value)
    {
        return write_register(gs, address, value) &&
            (!gpu_only || write_register(gpu_gs, address, value));
    };
    const auto upload = [&](uint32_t bp, uint32_t cpsm, uint32_t bw,
                            uint32_t x, uint32_t y, uint32_t width,
                            uint32_t height, uint32_t seed)
    {
        const uint32_t qwc = (width * height * (cpsm == 0u ? 4u : 2u) + 15u) / 16u;
        std::vector<uint8_t> bytes(qwc * 16u);
        for (auto& byte : bytes)
        {
            seed = seed * 1664525u + 1013904223u;
            byte = static_cast<uint8_t>(seed >> 24u);
        }
        return reg(0x50u, (uint64_t{bp} << 32u) |
                   (uint64_t{bw} << 48u) | (uint64_t{cpsm} << 56u)) &&
            reg(0x51u, (uint64_t{x} << 32u) | (uint64_t{y} << 48u)) &&
            reg(0x52u, width | (uint64_t{height} << 32u)) &&
            reg(0x53u, 0u) && write_image(gs, bytes.data(), qwc) &&
            (!gpu_only || write_image(gpu_gs, bytes.data(), qwc));
    };
    const auto load = [&](uint32_t address, uint32_t psm, uint32_t cbp,
                          uint32_t cpsm, uint32_t csm, uint32_t csa, uint32_t cld)
    {
        return reg(address, (uint64_t{psm} << 20u) |
            (uint64_t{cbp} << 37u) | (uint64_t{cpsm} << 51u) |
            (uint64_t{csm} << 55u) | (uint64_t{csa} << 56u) |
            (uint64_t{cld} << 61u));
    };
    const auto compare = [&]()
    {
        std::array<uint32_t, 512> actual{};
        if (!gpu::read_clut_checked(actual.data(), actual.size()))
        {
            return false;
        }
        for (size_t i = 0u; i < actual.size(); ++i)
        {
            uint32_t value = 0u;
            if (gpu_only && (gpu_gs.read_clut_entry(static_cast<uint32_t>(i), value) !=
                    gs.state().m_clut_valid[i] ||
                (gs.state().m_clut_valid[i] && value != actual[i])))
            {
                std::fprintf(stderr, "GPU-only CLUT accessor mismatch slot=%zu\n", i);
                return false;
            }
            if (actual[i] != gs.state().m_clut[i])
            {
                std::fprintf(stderr, "CLUT mismatch slot=%zu CPU=%08x GPU=%08x\n",
                    i, gs.state().m_clut[i], actual[i]);
                return false;
            }
        }
        return true;
    };
    constexpr uint32_t bp = 0x100u;
    if (!upload(bp, 0u, 1u, 0u, 0u, 16u, 16u, 1u) ||
        !load(6u, 0x13u, bp, 0u, 0u, 0u, 2u) || !compare() ||
        !upload(bp, 0u, 1u, 0u, 0u, 16u, 16u, 2u) ||
        !load(7u, 0x13u, bp, 0u, 0u, 0u, 4u) ||
        !load(6u, 0x13u, bp, 0u, 0u, 0u, 7u) || !compare() ||
        !load(0x17u, 0x13u, bp, 0u, 0u, 0u, 3u) || !compare() ||
        !upload(bp, 0u, 1u, 0u, 0u, 16u, 16u, 3u) ||
        !load(0x16u, 0x13u, bp, 0u, 0u, 0u, 5u) || !compare() ||
        !load(6u, 0x13u, bp, 0u, 0u, 0u, 1u) || !compare())
    {
        return false;
    }
    for (uint32_t cpsm : {0u, 2u, 0x0au})
    {
        for (uint32_t eight : {0u, 1u})
        {
            const uint32_t psm = eight ? 0x13u : 0x14u;
            const uint32_t entries = eight ? 256u : 16u;
            if (!upload(bp, cpsm, 1u, 0u, 0u, eight ? 16u : 8u,
                        eight ? 16u : 2u, cpsm + entries) ||
                !load(6u, psm, bp, cpsm, 0u, 3u, 1u) || !compare() ||
                !upload(bp, cpsm, 6u, 16u, 7u, entries, 1u, cpsm + entries + 1u) ||
                !reg(0x1cu, 6u | (1u << 6u) | (7u << 12u)) ||
                !load(7u, psm, bp, cpsm, 1u, 29u, 1u) || !compare())
            {
                return false;
            }
        }
    }
    std::puts("GS CPU/GPU CLUT snapshots, CLD/TEX2, CSM1/CSM2: PASS");
    return true;
}

bool compare_transfer_formats(ee::c_ee_webgpu_bridge& bridge, bool gpu_only = false)
{
    // A fresh zero-filled GPU VRAM/CLUT and CPU GS receive the exact
    // same accepted GIF events. Compare raw physical bytes, including
    // untouched lanes, rather than the rendered image or a checksum.
    using namespace ps2::gs;
    std::vector<uint32_t> zeros(kMemorySize / 4u, 0u);
    gpu::write_state(zeros, 1u, std::vector<uint32_t>(512u, 0u));
    ee::c_ee_gs_state gs{};
    gs.bind_committed_event_observer(&bridge,
        &ee::c_ee_webgpu_bridge::committed_gif_events);
    ee::c_ee_gs_state gpu_gs{};
    if (gpu_only)
    {
        gs.bind_committed_event_observer(nullptr, nullptr);
        gpu_gs.bind_committed_event_observer(&bridge,
            &ee::c_ee_webgpu_bridge::committed_gif_events);
        if (!gpu_gs.enable_gpu_authority(&bridge,
                &ee::c_ee_webgpu_bridge::read_vram, &ee::c_ee_webgpu_bridge::read_clut))
        {
            return false;
        }
    }
    std::vector<uint8_t> actual(kMemorySize, 0u);
    struct s_format
    {
        uint32_t m_psm;
        uint32_t m_bits;
    };
    constexpr s_format formats[] =
    {
        {0x00u, 32u}, {0x01u, 24u}, {0x02u, 16u}, {0x0au, 16u},
        {0x13u, 8u}, {0x14u, 4u}, {0x1bu, 8u}, {0x24u, 4u},
        {0x2cu, 4u}, {0x30u, 32u}, {0x31u, 24u},
        {0x32u, 16u}, {0x3au, 16u}
    };
    for (const auto& format : formats)
    {
        // Reuse a nonzero base to exercise preservation of previously
        // written lanes, cross GS pages, and wrap the 4 MiB address.
        constexpr uint32_t width = 137u;
        constexpr uint32_t height = 3u;
        constexpr uint32_t base = 0x3fffu;
        constexpr uint32_t bw = 4u;
        constexpr uint32_t x = 5u;
        constexpr uint32_t y = 31u;
        const uint32_t qwc = (width * height * format.m_bits + 127u) / 128u;
        std::vector<uint8_t> payload(qwc * 16u);
        uint32_t seed = 0x12345678u ^ format.m_psm;
        for (auto& byte : payload)
        {
            seed = seed * 1664525u + 1013904223u;
            byte = static_cast<uint8_t>(seed >> 24u);
        }
        const auto transfer = [&](ee::c_ee_gs_state& target)
        {
            return write_register(target, 0x50u, (uint64_t{base} << 32u) |
                    (uint64_t{bw} << 48u) | (uint64_t{format.m_psm} << 56u)) &&
                write_register(target, 0x51u, (uint64_t{x} << 32u) | (uint64_t{y} << 48u)) &&
                write_register(target, 0x52u, width | (uint64_t{height} << 32u)) &&
                write_register(target, 0x53u, 0u) &&
                write_image(target, payload.data(), 1u) &&
                write_image(target, payload.data() + 16u, qwc - 1u);
        };
        if (!transfer(gs) || (gpu_only && !transfer(gpu_gs)) ||
            !gpu::download_checked(actual.data()))
        {
            std::fprintf(stderr, "GS transfer/readback failed PSM=%02x\n", format.m_psm);
            return false;
        }
        if (gpu_only && (gpu_gs.vram() != actual ||
            gpu_gs.state().m_transfer_pixels_written != gs.state().m_transfer_pixels_written ||
            gpu_gs.state().m_transfer_pending_size != gs.state().m_transfer_pending_size))
        {
            std::fprintf(stderr, "GPU-only transfer cursor/readback mismatch PSM=%02x\n", format.m_psm);
            return false;
        }
        const auto& expected = gs.vram();
        const auto mismatch = std::mismatch(expected.begin(), expected.end(), actual.begin());
        if (mismatch.first != expected.end())
        {
            std::fprintf(stderr, "GS CPU/GPU transfer mismatch PSM=%02x offset=%zx CPU=%02x GPU=%02x\n",
                format.m_psm, static_cast<size_t>(mismatch.first - expected.begin()),
                static_cast<unsigned>(*mismatch.first), static_cast<unsigned>(*mismatch.second));
            return false;
        }
        std::printf("GS CPU/GPU transfer PSM=%02x: PASS\n", format.m_psm);
    }
    // Invalid requests must not touch the destination.
    const auto original = actual;
    return !gpu::download_checked(actual.data(), 1u, 4u) &&
           !gpu::download_checked(actual.data(), kMemorySize, 4u) &&
           !gpu::download_checked(nullptr) && actual == original;
}
}

bool test_gpu_only_transactions(ee::c_ee_webgpu_bridge& bridge)
{
    using namespace ps2::gs;
    gpu::write_state(std::vector<uint32_t>(kMemorySize / 4u, 0u), 1u,
                     std::vector<uint32_t>(512u, 0u));
    ee::c_ee_gs_state cpu{}, gs{};
    gs.bind_committed_event_observer(&bridge,
        &ee::c_ee_webgpu_bridge::committed_gif_events);
    if (!gs.enable_gpu_authority(&bridge,
            &ee::c_ee_webgpu_bridge::read_vram, &ee::c_ee_webgpu_bridge::read_clut))
    {
        return false;
    }
    const auto reg = [&](uint32_t address, uint64_t value)
    {
        return write_register(cpu, address, value) && write_register(gs, address, value);
    };
    constexpr uint32_t bp = 0x200u;
    const uint64_t layout = (uint64_t{bp} << 32u) | (uint64_t{1} << 48u);
    std::array<uint8_t, 32> bytes{};
    for (size_t i = 0u; i < bytes.size(); ++i)
    {
        bytes[i] = static_cast<uint8_t>(i + 1u);
    }
    if (!reg(0x50u, layout) || !reg(0x51u, 0u) ||
        !reg(0x52u, 8u | (uint64_t{1} << 32u)) || !reg(0x53u, 0u))
    {
        return false;
    }
    // A late invalid register must not submit the earlier IMAGE.
    ee::s_ee_gif_event events[2]{};
    events[0].m_type = ee::e_ee_gif_event_type::image;
    events[0].m_qwc = 1u;
    events[1].m_type = ee::e_ee_gif_event_type::packed;
    events[1].m_byte_offset = 16u;
    events[1].m_register = 0xeu;
    events[1].m_word1 = 0x61u; // FINISH remains unsupported
    if (gs.consume(events, 2u, bytes.data(), 2u) ||
        gs.state().m_transfer_pixels_written != 0u || gs.vram() != cpu.vram() ||
        !write_image(cpu, bytes.data(), 2u) || !write_image(gs, bytes.data(), 2u) ||
        gs.vram() != cpu.vram())
    {
        std::fprintf(stderr, "GPU-only IMAGE rollback/retry mismatch\n");
        return false;
    }
    // Overlapping local copy with reversed X reads a source snapshot.
    if (!reg(0x50u, layout | bp | (uint64_t{1} << 16u)) ||
        !reg(0x51u, (uint64_t{2} << 32u) | (uint64_t{1} << 59u)) ||
        !reg(0x52u, 6u | (uint64_t{1} << 32u)) ||
        !reg(0x53u, 2u) || gs.vram() != cpu.vram() ||
        gs.state().m_local_copy_pixels != cpu.state().m_local_copy_pixels)
    {
        std::fprintf(stderr, "GPU-only overlapping local copy mismatch\n");
        return false;
    }
    // A changed transfer layout is rejected before any new pixel commit.
    if (!write_register(gs, 0x50u, layout) ||
        !write_register(gs, 0x51u, 0u) ||
        !write_register(gs, 0x52u, 8u | (uint64_t{1} << 32u)) ||
        !write_register(gs, 0x53u, 0u) ||
        !write_register(gs, 0x51u, uint64_t{1} << 32u) ||
        write_image(gs, bytes.data(), 1u) ||
        gs.state().m_transfer_pixels_written != 0u || gs.vram() != cpu.vram())
    {
        std::fprintf(stderr, "GPU-only transfer mutation did not fail closed\n");
        return false;
    }
    std::puts("GPU-only transactional rejection, retry and overlapping local copy: PASS");
    return true;
}

// Sample a 4x4 uploaded texture over an 8x8 sprite. The diagonal
// corner at (2,2) changes only with Scale2x enabled. Nearest sampling
// must preserve exact colours (including an opaque GS alpha).
bool test_texture_upscale()
{
    using namespace ps2::gs;
    constexpr uint32_t black = 0x80000000u, red = 0x800000ffu;
    const std::array<uint32_t, 16> pixels{
        black, red, black, black,
        red, black, black, black,
        black, black, black, black,
        black, black, black, black,
    };
    State state{};
    state.bitbltbuf = (uint64_t{128} << 32u) | (uint64_t{1} << 48u);
    state.trxreg = 4u | (uint64_t{4} << 32u);
    state.trxdir = 0u;
    gpu::image_begin(state);
    gpu::image_data(reinterpret_cast<const uint8_t*>(pixels.data()), sizeof(pixels));
    state.prim = 6u | 0x10u | 0x100u;
    state.prmodecont = 1u;
    state.ctx[0].frame = uint64_t{1} << 16u;
    state.ctx[0].zbuf = uint64_t{1} << 32u;
    state.ctx[0].scissor = (uint64_t{63} << 16u) | (uint64_t{63} << 48u);
    state.ctx[0].tex0 = 128u | (uint64_t{1} << 14u) |
        (uint64_t{2} << 26u) | (uint64_t{2} << 30u) |
        (uint64_t{1} << 34u) | (uint64_t{1} << 35u);
    state.ctx[0].clamp = 5u;
    // In the standalone GPU entry point, register-change notifications
    // are supplied explicitly before using the next GS state.
    gpu::texflush();
    std::array<Vertex, 2> vertices{};
    vertices[0].q = vertices[1].q = 1.0f;
    vertices[1].x = vertices[1].y = 128u;
    vertices[1].u = vertices[1].v = 64u;
    vertices[1].a = 128u;
    gpu::draw(state, vertices.data(), 2);
    gpu::flush();
    std::vector<uint32_t> rgba;
    uint32_t width = 0u, height = 0u;
    const char* scale = std::getenv("PS2_TEXTURE_UPSCALE");
    const bool enabled = scale != nullptr && scale[0] == '2';
    if (!gpu::display({0u, 1u, PSMCT32, 0u, 0u, 8u, 8u, false}, rgba, width, height) ||
        width != 8u || height != 8u || rgba.size() != 64u ||
        (rgba[18] & 0xffffffu) != ((enabled ? red : black) & 0xffffffu) ||
        (rgba[19] & 0xffffffu) != 0u)
    {
        std::fprintf(stderr, "texture upscale corner mismatch: %08x %08x (enabled=%u)\n",
            rgba.size() > 19u ? rgba[18] : 0u, rgba.size() > 19u ? rgba[19] : 0u,
            enabled ? 1u : 0u);
        return false;
    }
    return true;
}

// A fractional sprite covers a 2x2 red atlas region. The adjacent texels
// are green, so sampling outside the right/bottom edge is observable.
// Check both magnified sampling and the existing integer-snapped copy path.
bool test_fractional_sprite_edges(uint32_t scale)
{
    using namespace ps2::gs;
    constexpr uint32_t red = 0x800000ffu;
    constexpr uint32_t green = 0x8000ff00u;
    const std::array<uint32_t, 16> pixels{
        red, red, green, green,
        red, red, green, green,
        green, green, green, green,
        green, green, green, green,
    };
    for (const bool snapped : {false, true})
    {
        gpu::write_state(std::vector<uint32_t>(kMemorySize / 4u, 0u), 1u,
                         std::vector<uint32_t>(512u, 0u));
        State state{};
        state.bitbltbuf = (uint64_t{128} << 32u) | (uint64_t{1} << 48u);
        state.trxreg = 4u | (uint64_t{4} << 32u);
        state.trxdir = 0u;
        gpu::image_begin(state);
        gpu::image_data(reinterpret_cast<const uint8_t*>(pixels.data()), sizeof(pixels));
        state.prim = 6u | 0x10u | 0x100u;
        state.prmodecont = 1u;
        state.ctx[0].frame = uint64_t{1} << 16u;
        state.ctx[0].zbuf = uint64_t{1} << 32u;
        state.ctx[0].scissor = (uint64_t{63} << 16u) | (uint64_t{63} << 48u);
        state.ctx[0].tex0 = 128u | (uint64_t{1} << 14u) |
            (uint64_t{2} << 26u) | (uint64_t{2} << 30u) |
            (uint64_t{1} << 34u) | (uint64_t{1} << 35u);
        state.ctx[0].clamp = 5u;
        gpu::texflush();
        std::array<Vertex, 2> vertices{};
        vertices[0].q = vertices[1].q = 1.0f;
        vertices[0].x = vertices[0].y = 8u;
        vertices[1].x = vertices[1].y = snapped ? 40u : 72u;
        vertices[1].u = vertices[1].v = 32u;
        vertices[1].a = 128u;
        gpu::draw(state, vertices.data(), 2);
        gpu::flush();
        std::vector<uint32_t> rgba;
        uint32_t width = 0u, height = 0u;
        if (!gpu::display({0u, 1u, PSMCT32, 0u, 0u, 8u, 8u, false}, rgba, width, height) ||
            width != 8u * scale || height != 8u * scale ||
            rgba.size() != static_cast<size_t>(width) * height)
        {
            return false;
        }
        const uint32_t first = snapped ? scale : (scale + 1u) / 2u;
        const uint32_t end = snapped ? 3u * scale : 4u * scale + (scale + 1u) / 2u;
        for (uint32_t y = 0u; y < height; ++y)
        {
            for (uint32_t x = 0u; x < width; ++x)
            {
                const bool inside = x >= first && x < end && y >= first && y < end;
                const uint32_t expected = inside ? (red & 0xffffffu) : 0u;
                if ((rgba[y * width + x] & 0xffffffu) != expected)
                {
                    std::fprintf(stderr, "sprite edge mismatch at (%u,%u), scale=%u snapped=%u: %08x expected %08x\n",
                        x, y, scale, snapped ? 1u : 0u, rgba[y * width + x], expected);
                    return false;
                }
            }
        }
    }
    std::printf("fractional sprite edges, scale=%u: PASS\n", scale);
    return true;
}

int main(int argc, char** argv)
{
    using ps2::gs::gpu::DisplaySource;
    ee::c_ee_webgpu_bridge bridge{};
    if (!bridge.init())
    {
        // No WebGPU adapter available on this runner.
        // CTest may report this as skipped; strict CI can require one.
        std::fprintf(stderr, "native WebGPU initialization failed\n");
        return std::getenv("EE_WEBGPU_REQUIRE_ADAPTER") ? 1 : 77;
    }

    if (argc == 2)
    {
        const int scale = std::atoi(argv[1]);
        return scale >= 1 && scale <= 4 && test_fractional_sprite_edges(static_cast<uint32_t>(scale)) ? 0 : 1;
    }

    ps2::gs::State state{};
    state.bitbltbuf = uint64_t{1} << 48u; // DBP=0, DBW=1, PSMCT32
    state.trxpos = 0u;
    state.trxreg = 1u | (uint64_t{1} << 32u); // one pixel
    state.trxdir = 0u;
    const uint8_t pixel[16] = {
        0x33u, 0x66u, 0x99u, 0xffu, 0u, 0u, 0u, 0u,
        0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
    };
    ps2::gs::gpu::image_begin(state);
    ps2::gs::gpu::image_data(pixel, sizeof(pixel));
    ps2::gs::gpu::flush();

    const DisplaySource source{
        0u, 1u, ps2::gs::PSMCT32, 0u, 0u, 1u, 1u, false
    };
    std::vector<uint32_t> rgba;
    uint32_t width = 0u, height = 0u;
    if (!ps2::gs::gpu::display(source, rgba, width, height) ||
        width != 1u || height != 1u || rgba.size() != 1u ||
        (rgba[0] & 0x00ffffffu) == 0u)
    {
        std::fprintf(stderr,
            "native GS WebGPU upload/display failed: %ux%u pixels=%zu"
            " first=%08x\n",
            width, height, rgba.size(), rgba.empty() ? 0u : rgba.front());
        return 1;
    }

    // Exercise the actual raster compute pipeline, not merely the
    // host-to-local upload/GS display compute pipelines. The 1x1
    // point primitive is written at (2,2), away from the texture upload.
    state.prim = 0u; // point
    state.prmodecont = 1u;
    state.ctx[0].frame = uint64_t{1} << 16u; // FBW=1, PSMCT32
    state.ctx[0].scissor =
        (uint64_t{63} << 16u) | (uint64_t{63} << 48u);
    ps2::gs::Vertex vertex{};
    vertex.x = 32u;
    vertex.y = 32u;
    vertex.z = 0u;
    vertex.r = 0x11u;
    vertex.g = 0x55u;
    vertex.b = 0xaau;
    vertex.a = 0x80u;
    vertex.q = 1.0f;
    ps2::gs::gpu::draw(state, &vertex, 1);
    ps2::gs::gpu::flush();

    const DisplaySource raster_source{
        0u, 1u, ps2::gs::PSMCT32, 0u, 0u, 4u, 4u, false
    };
    rgba.clear();
    width = height = 0u;
    if (!ps2::gs::gpu::display(
            raster_source, rgba, width, height) ||
        width != 4u || height != 4u || rgba.size() != 16u ||
        (rgba[2u + 2u * 4u] & 0x00ffffffu) == 0u)
    {
        std::fprintf(stderr,
            "native GS WebGPU point raster failed: %ux%u pixels=%zu "
            "at(2,2)=%08x\n",
            width, height, rgba.size(),
            rgba.size() >= 11u ? rgba[10u] : 0u);
        return 1;
    }

    // The CPU reference never rasterized the point above. Guest reverse
    // DMA must nevertheless observe its actual GPU color, with zero
    // padding, rather than returning CPU mirror zeros.
    {
        ee::c_ee_gs_state gs{};
        gs.bind_committed_event_observer(&bridge,
            &ee::c_ee_webgpu_bridge::committed_gif_events);
        gs.bind_vram_readback(&bridge, &ee::c_ee_webgpu_bridge::read_vram);
        std::array<uint8_t, 16> downloaded{};
        if (!write_register(gs, 0x50u, uint64_t{1} << 16u) ||
            !write_register(gs, 0x51u, 2u | (uint64_t{2} << 16u)) ||
            !write_register(gs, 0x52u, 1u | (uint64_t{1} << 32u)) ||
            !write_register(gs, 0x53u, 1u) ||
            !gs.read_image(downloaded.data(), 1u) ||
            downloaded[0] != 0x11u || downloaded[1] != 0x55u ||
            downloaded[2] != 0xaau ||
            !std::all_of(downloaded.begin() + 4, downloaded.end(),
                [](uint8_t value) { return value == 0u; }))
        {
            std::fprintf(stderr, "GPU raster -> guest reverse DMA failed\n");
            return 1;
        }
        std::puts("GPU raster -> guest reverse DMA: PASS");
    }

    if (!test_texture_upscale() || !compare_transfer_formats(bridge) ||
        !compare_transfer_formats(bridge, true) || !compare_clut(bridge) ||
        !compare_clut(bridge, true) || !test_gpu_only_transactions(bridge))
    {
        return 1;
    }

    std::printf("native GS WebGPU compute: PASS "
                "(upload=%08x point=%08x)\n", rgba[0], rgba[10u]);
    // The existing GPU-only rollback and overlap fixture also runs
    // through the deferred observer. VRAM readback fences must drain
    // the original committed order, not sample stale GPU state.
    if (!bridge.enable_async() || !test_gpu_only_transactions(bridge) ||
        !bridge.flush_committed() || !bridge.worker_healthy())
    {
        std::fprintf(stderr, "deferred WebGPU transaction parity failed\n");
        return 1;
    }
    bridge.write_worker_statistics(stderr);
    ps2::gs::gpu::wait_idle();
    ps2::gs::gpu::collect_timestamp_profile();
    const auto timestamps = ps2::gs::gpu::timestamp_profile();
    if (timestamps.m_compute_passes == 0u ||
        timestamps.m_submitted_queries > timestamps.m_compute_passes ||
        timestamps.m_completed_queries + timestamps.m_failed_queries >
            timestamps.m_submitted_queries ||
        timestamps.m_submitted_queries - timestamps.m_completed_queries -
            timestamps.m_failed_queries > timestamps.m_slot_capacity ||
        (timestamps.m_supported && timestamps.m_slot_capacity != 8u) ||
        (!timestamps.m_supported && (timestamps.m_submitted_queries != 0u ||
            timestamps.m_slot_capacity != 0u)))
    {
        std::fprintf(stderr, "GPU timestamp accounting is inconsistent\n");
        return 1;
    }
    ee::write_gpu_timestamp_profile_json(stderr, timestamps);
    std::fputc('\n', stderr);
    return 0;
}
