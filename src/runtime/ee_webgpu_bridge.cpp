#include "ee_webgpu_bridge.h"
#include "ee_runtime_profile.h"
#include "ee_gs_presentation_probe.h"

#include "ps2_webgpu/gs/gpu/gpu.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace ee
{
namespace
{
uint32_t lane32(uint64_t lo, uint64_t hi, uint32_t lane)
{
    const uint64_t word = lane < 2u ? lo : hi;
    return static_cast<uint32_t>(word >> ((lane & 1u) * 32u));
}

float float_bits(uint32_t bits)
{
    float value = 0.0f;
    static_assert(sizeof(value) == sizeof(bits));
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}
bool make_display_source(
    const s_ee_gs_display_registers& registers, uint32_t crt_mode,
    ps2::gs::gpu::DisplaySource& src)
{
    if ((registers.m_pmode & 3u) == 0u ||
        (crt_mode != 2u && crt_mode != 3u && crt_mode != 0x50u))
    {
        return false;
    }
    const uint32_t circuit = (registers.m_pmode & 2u) != 0u ? 1u : 0u;
    const uint64_t fb = registers.m_dispfb[circuit];
    const uint64_t disp = registers.m_display[circuit];
    const uint32_t base = (static_cast<uint32_t>(fb) & 0x1ffu) * 32u;
    const uint32_t fbw = static_cast<uint32_t>((fb >> 9u) & 0x3fu);
    const uint32_t psm = static_cast<uint32_t>((fb >> 15u) & 0x1fu);
    const uint32_t dbx = static_cast<uint32_t>((fb >> 32u) & 0x7ffu);
    const uint32_t dby = static_cast<uint32_t>((fb >> 43u) & 0x7ffu);
    if (psm != 0u && psm != 1u && psm != 2u && psm != 0x0au)
    {
        return false;
    }

    const uint32_t magh = static_cast<uint32_t>((disp >> 23u) & 0xfu) + 1u;
    const uint32_t magv = static_cast<uint32_t>((disp >> 27u) & 3u) + 1u;
    const uint32_t dw = static_cast<uint32_t>((disp >> 32u) & 0xfffu) + 1u;
    const uint32_t raw_dh =
        static_cast<uint32_t>((disp >> 44u) & 0x7ffu) + 1u;
    const uint32_t dy = static_cast<uint32_t>((disp >> 12u) & 0x7ffu);
    if (crt_mode == 0x50u && (registers.m_smode2 & 1u) != 0u)
    {
        return false;
    }
    const bool pal = crt_mode == 3u;
    const uint32_t scale = (registers.m_smode2 & 1u) != 0u ? 2u : 1u;
    const uint32_t lines = (pal ? 288u : 240u) * scale;
    const uint32_t top = (pal ? 36u : 25u) * scale;
    const uint32_t span = (pal ? 256u : 224u) * scale;
    const uint32_t below = dy > top ? std::min(dy - top, span) : 0u;
    // DTV 480p already describes full progressive rows. The legacy
    // NTSC/PAL field crop would incorrectly truncate a 448-line buffer
    // to 240 lines. Respect the programmed DH and MAGV, capped at 480.
    const uint32_t dh = crt_mode == 0x50u ? std::min(raw_dh, 480u) :
        std::min(raw_dh, std::min(lines, below != 0u ? span - below : lines));
    const uint32_t w = dw / magh;
    const uint32_t h = dh / magv;
    if (w == 0u || h == 0u || w > 2048u || h > 2048u ||
        dbx + w > 2048u || dby + h > 2048u)
    {
        return false;
    }

    src = ps2::gs::gpu::DisplaySource{
        base, fbw, psm, dbx, dby, w, h,
        (registers.m_smode2 & 3u) == 3u,
        (registers.m_smode2 & 1u) != 0u
    };
    return true;
}
} // namespace

bool c_ee_webgpu_bridge::init()
{
    if (m_ready)
    {
        return true;
    }

    m_packed_direct = false;
    if (const char* direct = std::getenv("PS2_GS_PACKED_DIRECT"))
    {
        if (std::strcmp(direct, "1") == 0)
        {
            m_packed_direct = true;
        }
        else if (std::strcmp(direct, "0") != 0)
        {
            std::fprintf(stderr, "invalid PS2_GS_PACKED_DIRECT (expected 0 or 1)\n");
            return false;
        }
    }
    std::fprintf(stderr, "[gpu] gs packed_direct=%u\n", m_packed_direct ? 1u : 0u);
    m_state_write_reuse = false;
    if (const char* reuse = std::getenv("PS2_GS_STATE_WRITE_REUSE"))
    {
        if (std::strcmp(reuse, "1") == 0)
        {
            m_state_write_reuse = true;
        }
        else if (std::strcmp(reuse, "0") != 0)
        {
            std::fprintf(stderr, "invalid PS2_GS_STATE_WRITE_REUSE (expected 0 or 1)\n");
            return false;
        }
    }
    std::fprintf(stderr, "[gpu] gs state_write_reuse=%u\n",
        m_state_write_reuse ? 1u : 0u);
    m_vertex_pairs = false;
    if (const char* pairs = std::getenv("PS2_GS_VERTEX_PAIRS"))
    {
        if (std::strcmp(pairs, "1") == 0)
        {
            m_vertex_pairs = true;
        }
        else if (std::strcmp(pairs, "0") != 0)
        {
            std::fprintf(stderr, "invalid PS2_GS_VERTEX_PAIRS (expected 0 or 1)\n");
            return false;
        }
    }
    std::fprintf(stderr, "[gpu] gs vertex_pairs=%u\n", m_vertex_pairs ? 1u : 0u);
    m_vertex_triplets = false;
    if (const char* triplets = std::getenv("PS2_GS_VERTEX_TRIPLETS"))
    {
        if (std::strcmp(triplets, "1") == 0)
        {
            m_vertex_triplets = true;
        }
        else if (std::strcmp(triplets, "0") != 0)
        {
            std::fprintf(stderr, "invalid PS2_GS_VERTEX_TRIPLETS (expected 0 or 1)\n");
            return false;
        }
    }
    std::fprintf(stderr, "[gpu] gs vertex_triplets=%u\n", m_vertex_triplets ? 1u : 0u);
    m_bulk_positions = false;
    if (const char* bulk = std::getenv("PS2_GS_BULK_POSITIONS"))
    {
        if (std::strcmp(bulk, "1") == 0)
        {
            m_bulk_positions = true;
        }
        else if (std::strcmp(bulk, "0") != 0)
        {
            std::fprintf(stderr, "invalid PS2_GS_BULK_POSITIONS (expected 0 or 1)\n");
            return false;
        }
    }
    std::fprintf(stderr, "[gpu] gs bulk_positions=%u\n", m_bulk_positions ? 1u : 0u);
    // Native WebGPU compute mode, no window, SDL, JavaScript, or browser.
    m_ready = ps2::gs::gpu::init(ps2::gs::gpu::Mode::primary);
    if (m_ready)
    {
        m_state = {};
        m_state.q = 1.0f;
        m_clut_cbp0 = m_clut_cbp1 = 0xffffffffu;
        ++ps2::gs::g_setup_generation;
        if (const char* path = std::getenv("PS2_GS_CAPTURE"))
        {
            if (!m_capture.open(path))
            {
                std::fprintf(stderr, "GS capture unavailable: %s\n", path);
            }
        }
    }
    return m_ready;
}

bool c_ee_webgpu_bridge::active() const
{
    return m_ready;
}

uint64_t c_ee_webgpu_bridge::rendered_primitives() const
{
    return m_published_draw_count.load(std::memory_order_acquire);
}

bool c_ee_webgpu_bridge::enable_async()
{
    if (!m_ready || m_worker != nullptr)
    {
        return false;
    }
    try
    {
        m_worker = std::make_unique<c_ee_gs_worker>(this,
            [](void* user, const s_ee_gif_event* events, size_t count,
                const uint8_t* data, uint32_t qwc)
            {
                static_cast<c_ee_webgpu_bridge*>(user)->consume_now(
                    events, count, data, qwc);
            });
    }
    catch (...)
    {
        return false;
    }
    return true;
}

bool c_ee_webgpu_bridge::worker_healthy() const
{
    return !m_host_failed && (m_worker == nullptr || m_worker->healthy());
}

bool c_ee_webgpu_bridge::flush_committed()
{
    // The EE is the sole producer. No new work can be submitted between
    // this fence and the caller's readback/present/resize operation.
    const bool drained = m_worker == nullptr || m_worker->drain();
    return drained && !m_host_failed;
}

bool c_ee_webgpu_bridge::resize_surface(uint32_t width, uint32_t height)
{
    if (m_surface_width == width && m_surface_height == height)
    {
        return worker_healthy();
    }
    if (!flush_committed())
    {
        return false;
    }
    ps2::gs::gpu::resize_surface(width, height);
    m_surface_width = width;
    m_surface_height = height;
    return true;
}

void c_ee_webgpu_bridge::write_worker_statistics(FILE* output) const
{
    if (output != nullptr && m_worker != nullptr)
    {
        const auto stats = m_worker->statistics();
        std::fprintf(output,
            "GS async worker: submitted=%llu completed=%llu oversized=%llu "
            "execution_ns=%llu copy_ns=%llu fence_ns=%llu fence_calls=%llu "
            "backpressure_ns=%llu backpressure_waits=%llu "
            "peak_bytes=%llu peak_jobs=%llu event_bytes=%llu image_bytes=%llu healthy=%u\n",
            static_cast<unsigned long long>(stats.m_submitted),
            static_cast<unsigned long long>(stats.m_completed),
            static_cast<unsigned long long>(m_oversized_batches),
            static_cast<unsigned long long>(stats.m_execution_ns),
            static_cast<unsigned long long>(stats.m_submit_copy_ns),
            static_cast<unsigned long long>(stats.m_fence_wait_ns),
            static_cast<unsigned long long>(stats.m_fence_calls),
            static_cast<unsigned long long>(stats.m_backpressure_ns),
            static_cast<unsigned long long>(stats.m_backpressure_waits),
            static_cast<unsigned long long>(stats.m_peak_bytes),
            static_cast<unsigned long long>(stats.m_peak_jobs),
            static_cast<unsigned long long>(stats.m_event_bytes),
            static_cast<unsigned long long>(stats.m_image_bytes),
            worker_healthy() ? 1u : 0u);
    }
}

void c_ee_webgpu_bridge::kick(bool draw)
{
    auto& state = m_state;
    const uint32_t primitive = static_cast<uint32_t>(state.prim & 7u);
    const int needed =
        primitive == 0u || primitive == 7u ? 1 :
        primitive == 1u || primitive == 2u || primitive == 6u ? 2 : 3;
    if (state.count < needed)
    {
        return;
    }

    if (draw && primitive != 7u)
    {
        ps2::gs::gpu::draw(state, state.queue, needed);
        ++m_draw_count;
    }

    switch (primitive)
    {
    case 2u: // line strip
        state.queue[0] = state.queue[1];
        state.count = 1;
        break;
    case 4u: // triangle strip
        state.queue[0] = state.queue[1];
        state.queue[1] = state.queue[2];
        state.count = 2;
        break;
    case 5u: // triangle fan
        state.queue[1] = state.queue[2];
        state.count = 2;
        break;
    default:
        state.count = 0;
        break;
    }
}

void c_ee_webgpu_bridge::vertex(
    uint32_t x, uint32_t y, uint32_t z, uint8_t f, bool draw)
{
    auto& state = m_state;
    if (state.count >= 3)
    {
        state.count = 2;
    }
    auto& v = state.queue[state.count++];
    v.x = x;
    v.y = y;
    v.z = z;
    v.f = f;
    v.r = static_cast<uint8_t>(state.rgbaq);
    v.g = static_cast<uint8_t>(state.rgbaq >> 8u);
    v.b = static_cast<uint8_t>(state.rgbaq >> 16u);
    v.a = static_cast<uint8_t>(state.rgbaq >> 24u);
    v.q = float_bits(static_cast<uint32_t>(state.rgbaq >> 32u));
    v.s = float_bits(static_cast<uint32_t>(state.st));
    v.t = float_bits(static_cast<uint32_t>(state.st >> 32u));
    v.u = static_cast<uint32_t>(state.uv) & 0x3fffu;
    v.v = static_cast<uint32_t>(state.uv >> 16u) & 0x3fffu;
    kick(draw);
}

void c_ee_webgpu_bridge::refresh_clut(uint64_t tex0)
{
    const uint32_t cld = static_cast<uint32_t>((tex0 >> 61u) & 7u);
    const uint32_t cbp = static_cast<uint32_t>((tex0 >> 37u) & 0x3fffu);
    if (cld == 0u || cld >= 6u ||
        (cld == 4u && m_clut_cbp0 == cbp) ||
        (cld == 5u && m_clut_cbp1 == cbp))
    {
        return;
    }
    ps2::gs::gpu::load_clut(tex0, m_state.texclut);
    if (cld == 2u || cld == 4u)
    {
        m_clut_cbp0 = cbp;
    }
    else if (cld == 3u || cld == 5u)
    {
        m_clut_cbp1 = cbp;
    }
}

void c_ee_webgpu_bridge::register_write(uint32_t reg, uint64_t value)
{
    auto& s = m_state;
    // Pure state assignments can skip setup invalidation if unchanged.
    // Never admit PRIM, TEX0/TEX2, TEXFLUSH, TRXDIR, HWREG or unknown
    // registers: their ordering or side effects are not value-equivalent.
    if (m_state_write_reuse)
    {
        uint64_t* destination = nullptr;
        switch (reg)
        {
        case 0x08u: case 0x09u: destination = &s.ctx[reg - 0x08u].clamp; break;
        case 0x14u: case 0x15u: destination = &s.ctx[reg - 0x14u].tex1; break;
        case 0x18u: case 0x19u: destination = &s.ctx[reg - 0x18u].xyoffset; break;
        case 0x1au: destination = &s.prmodecont; break;
        case 0x1bu: destination = &s.prmode; break;
        case 0x1cu: destination = &s.texclut; break;
        case 0x22u: destination = &s.scanmsk; break;
        case 0x34u: case 0x35u: destination = &s.ctx[reg - 0x34u].miptbp1; break;
        case 0x36u: case 0x37u: destination = &s.ctx[reg - 0x36u].miptbp2; break;
        case 0x3bu: destination = &s.texa; break;
        case 0x3du: destination = &s.fogcol; break;
        case 0x40u: case 0x41u: destination = &s.ctx[reg - 0x40u].scissor; break;
        case 0x42u: case 0x43u: destination = &s.ctx[reg - 0x42u].alpha; break;
        case 0x44u: destination = &s.dimx; break;
        case 0x45u: destination = &s.dthe; break;
        case 0x46u: destination = &s.colclamp; break;
        case 0x47u: case 0x48u: destination = &s.ctx[reg - 0x47u].test; break;
        case 0x49u: destination = &s.pabe; break;
        case 0x4au: case 0x4bu: destination = &s.ctx[reg - 0x4au].fba; break;
        case 0x4cu: case 0x4du: destination = &s.ctx[reg - 0x4cu].frame; break;
        case 0x4eu: case 0x4fu: destination = &s.ctx[reg - 0x4eu].zbuf; break;
        default: break;
        }
        if (destination != nullptr)
        {
            ++m_state_write_stats.m_candidates;
            if (*destination == value)
            {
                ++m_state_write_stats.m_eliminated;
                return;
            }
            *destination = value;
            ++ps2::gs::g_setup_generation;
            return;
        }
    }

    // This mirrors the original reference GS register dispatch.
    // Only vertex/color/texture-coordinate writes preserve setup cache.
    switch (reg)
    {
    case 0x01u:
    case 0x02u:
    case 0x03u:
    case 0x04u:
    case 0x05u:
    case 0x0au:
    case 0x0cu:
    case 0x0du:
        break;
    default:
        ++ps2::gs::g_setup_generation;
        break;
    }

    switch (reg)
    {
    case 0x00u: s.prim = value; s.count = 0; break;
    case 0x01u: s.rgbaq = value; break;
    case 0x02u: s.st = value; break;
    case 0x03u: s.uv = value; break;
    case 0x04u:
    case 0x0cu:
        vertex(static_cast<uint32_t>(value) & 0xffffu,
               static_cast<uint32_t>(value >> 16u) & 0xffffu,
               static_cast<uint32_t>(value >> 32u) & 0xffffffu,
               static_cast<uint8_t>(value >> 56u), reg == 0x04u);
        break;
    case 0x05u:
    case 0x0du:
        vertex(static_cast<uint32_t>(value) & 0xffffu,
               static_cast<uint32_t>(value >> 16u) & 0xffffu,
               static_cast<uint32_t>(value >> 32u),
               static_cast<uint8_t>(s.fog >> 56u), reg == 0x05u);
        break;
    case 0x06u: case 0x07u:
        s.ctx[reg - 0x06u].tex0 = value;
        refresh_clut(value);
        break;
    case 0x08u: case 0x09u:
        s.ctx[reg - 0x08u].clamp = value;
        break;
    case 0x0au: s.fog = value; break;
    case 0x14u: case 0x15u:
        s.ctx[reg - 0x14u].tex1 = value;
        break;
    case 0x16u: case 0x17u:
    {
        auto& c = s.ctx[reg - 0x16u];
        constexpr uint64_t k_mask = 0xffffffe003f00000ull;
        c.tex0 = (c.tex0 & ~k_mask) | (value & k_mask);
        refresh_clut(c.tex0);
        break;
    }
    case 0x18u: case 0x19u:
        s.ctx[reg - 0x18u].xyoffset = value;
        break;
    case 0x1au: s.prmodecont = value; break;
    case 0x1bu: s.prmode = value; break;
    case 0x1cu: s.texclut = value; break;
    case 0x22u: s.scanmsk = value; break;
    case 0x34u: case 0x35u:
        s.ctx[reg - 0x34u].miptbp1 = value;
        break;
    case 0x36u: case 0x37u:
        s.ctx[reg - 0x36u].miptbp2 = value;
        break;
    case 0x3bu: s.texa = value; break;
    case 0x3du: s.fogcol = value; break;
    case 0x3fu: ps2::gs::gpu::texflush(); break;
    case 0x40u: case 0x41u:
        s.ctx[reg - 0x40u].scissor = value;
        break;
    case 0x42u: case 0x43u:
        s.ctx[reg - 0x42u].alpha = value;
        break;
    case 0x44u: s.dimx = value; break;
    case 0x45u: s.dthe = value; break;
    case 0x46u: s.colclamp = value; break;
    case 0x47u: case 0x48u:
        s.ctx[reg - 0x47u].test = value;
        break;
    case 0x49u: s.pabe = value; break;
    case 0x4au: case 0x4bu:
        s.ctx[reg - 0x4au].fba = value;
        break;
    case 0x4cu: case 0x4du:
        s.ctx[reg - 0x4cu].frame = value;
        break;
    case 0x4eu: case 0x4fu:
        s.ctx[reg - 0x4eu].zbuf = value;
        break;
    case 0x50u: s.bitbltbuf = value; break;
    case 0x51u: s.trxpos = value; break;
    case 0x52u: s.trxreg = value; break;
    case 0x53u:
        s.trxdir = value;
        if ((value & 3u) == 0u)
        {
            ps2::gs::gpu::image_begin(s);
        }
        else if ((value & 3u) == 2u)
        {
            ps2::gs::gpu::local_copy(s);
        }
        break;
    case 0x54u:
    {
        uint8_t bytes[8]{};
        for (uint32_t i = 0; i < 8u; ++i)
        {
            bytes[i] = static_cast<uint8_t>(value >> (i * 8u));
        }
        ps2::gs::gpu::image_data(bytes, 8u);
        break;
    }
    default:
        break;
    }
}

void c_ee_webgpu_bridge::packed_write(
    uint32_t reg, uint64_t low, uint64_t high)
{
    const uint32_t a = lane32(low, high, 0u);
    const uint32_t b = lane32(low, high, 1u);
    const uint32_t c = lane32(low, high, 2u);
    const uint32_t d = lane32(low, high, 3u);
    // These packed registers never invalidate the setup cache in
    // register_write. Bypass the intermediate 64-bit register encoding
    // and second register dispatch for the common vertex stream.
    if (m_packed_direct)
    {
        switch (reg)
        {
        case 0x01u:
        {
            uint32_t qbits = 0u;
            std::memcpy(&qbits, &m_state.q, sizeof(qbits));
            m_state.rgbaq = (a & 0xffu) |
                (static_cast<uint64_t>(b & 0xffu) << 8u) |
                (static_cast<uint64_t>(c & 0xffu) << 16u) |
                (static_cast<uint64_t>(d & 0xffu) << 24u) |
                (static_cast<uint64_t>(qbits) << 32u);
            return;
        }
        case 0x02u:
            m_state.st = low;
            m_state.q = float_bits(c);
            return;
        case 0x03u:
            m_state.uv = (a & 0x3fffu) |
                (static_cast<uint64_t>(b & 0x3fffu) << 16u);
            return;
        case 0x04u:
        case 0x0cu:
            vertex(a & 0xffffu, b & 0xffffu, (c >> 4u) & 0xffffffu,
                static_cast<uint8_t>((d >> 4u) & 0xffu),
                reg == 0x04u && ((high >> 47u) & 1u) == 0u);
            return;
        case 0x05u:
        case 0x0du:
            vertex(a & 0xffffu, b & 0xffffu, c,
                static_cast<uint8_t>(m_state.fog >> 56u),
                reg == 0x05u && ((high >> 47u) & 1u) == 0u);
            return;
        case 0x0au:
            m_state.fog = static_cast<uint64_t>((d >> 4u) & 0xffu) << 56u;
            return;
        default:
            break;
        }
    }
    switch (reg)
    {
    case 0x00u:
        register_write(0x00u, low & 0x7ffu);
        break;
    case 0x01u:
    {
        uint32_t qbits = 0u;
        std::memcpy(&qbits, &m_state.q, sizeof(qbits));
        register_write(0x01u,
            (a & 0xffu) | (static_cast<uint64_t>(b & 0xffu) << 8u) |
            (static_cast<uint64_t>(c & 0xffu) << 16u) |
            (static_cast<uint64_t>(d & 0xffu) << 24u) |
            (static_cast<uint64_t>(qbits) << 32u));
        break;
    }
    case 0x02u:
        register_write(0x02u, low);
        m_state.q = float_bits(c);
        break;
    case 0x03u:
        register_write(0x03u,
            (a & 0x3fffu) | (static_cast<uint64_t>(b & 0x3fffu) << 16u));
        break;
    case 0x04u: case 0x0cu:
        register_write(
            (reg == 0x0cu || ((high >> 47u) & 1u)) ? 0x0cu : 0x04u,
            (a & 0xffffu) | (static_cast<uint64_t>(b & 0xffffu) << 16u) |
            (static_cast<uint64_t>((c >> 4u) & 0xffffffu) << 32u) |
            (static_cast<uint64_t>((d >> 4u) & 0xffu) << 56u));
        break;
    case 0x05u: case 0x0du:
        register_write(
            (reg == 0x0du || ((high >> 47u) & 1u)) ? 0x0du : 0x05u,
            (a & 0xffffu) | (static_cast<uint64_t>(b & 0xffffu) << 16u) |
            (static_cast<uint64_t>(c) << 32u));
        break;
    case 0x0au:
        register_write(0x0au, static_cast<uint64_t>((d >> 4u) & 0xffu) << 56u);
        break;
    case 0x0eu:
        register_write(static_cast<uint32_t>(high & 0xffu), low);
        break;
    case 0x0fu:
        break;
    default:
        register_write(reg, low);
        break;
    }
}

void c_ee_webgpu_bridge::consume(
    const s_ee_gif_event* events, size_t count,
    const uint8_t* data, uint32_t qwc)
{
    // Capture on the sole producer, before either synchronous or async delivery.
    if (m_capture.active() && !m_capture.batch(events, count, data, qwc))
    {
        std::fprintf(stderr, "GS capture stopped: invalid batch, size limit or I/O error\n");
    }
    if (m_worker == nullptr)
    {
        consume_now(events, count, data, qwc);
        return;
    }
    if (!worker_healthy() || count == 0u)
    {
        return;
    }

    using result = c_ee_gs_worker::e_submit;
    const auto submitted = m_worker->submit(events, count, data, qwc);
    if (submitted == result::accepted)
    {
        return;
    }
    if (submitted == result::too_large && flush_committed())
    {
        // The borrowed source remains valid for this callback. Never
        // exceed queue storage just to preserve asynchronous execution.
        ++m_oversized_batches;
        try
        {
            consume_now(events, count, data, qwc);
            return;
        }
        catch (...)
        {
            // Observer failure is a host runtime failure, not a new
            // guest DMA outcome. Report it at the next boundary.
        }
    }
    m_host_failed = true;
}

void c_ee_webgpu_bridge::vertex_coordinate(const s_ee_gif_event& coordinate)
{
    if (coordinate.m_register == 0x02u)
    {
        m_state.st = coordinate.m_word0;
        if (coordinate.m_type == e_ee_gif_event_type::packed)
        {
            m_state.q = float_bits(static_cast<uint32_t>(coordinate.m_word1));
        }
    }
    else if (coordinate.m_type == e_ee_gif_event_type::packed)
    {
        m_state.uv = (coordinate.m_word0 & 0x3fffu) |
            ((coordinate.m_word0 >> 16u) & 0x3fff0000u);
    }
    else
    {
        m_state.uv = coordinate.m_word0;
    }
}

bool c_ee_webgpu_bridge::try_vertex_pair(
    const s_ee_gif_event& color, const s_ee_gif_event& position,
    const s_ee_gif_event* coordinate, bool coordinate_first)
{
    // Only adjacent same-encoding vertex attributes are admitted.
    // Validate the entire sequence before mutating any renderer state.
    // Never cross a tag, PRE, image, register side effect or batch boundary.
    if (color.m_register != 0x01u || color.m_type != position.m_type)
    {
        return false;
    }
    const auto reg = position.m_register;
    if (reg != 0x04u && reg != 0x05u && reg != 0x0cu && reg != 0x0du)
    {
        return false;
    }
    if (coordinate != nullptr &&
        (coordinate->m_type != color.m_type ||
            (coordinate->m_register != 0x02u && coordinate->m_register != 0x03u)))
    {
        return false;
    }
    if (color.m_type != e_ee_gif_event_type::packed &&
        color.m_type != e_ee_gif_event_type::reglist)
    {
        return false;
    }
    if (coordinate != nullptr && coordinate_first)
    {
        vertex_coordinate(*coordinate);
    }
    const bool fog = reg == 0x04u || reg == 0x0cu;
    if (color.m_type == e_ee_gif_event_type::packed)
    {
        uint32_t qbits = 0u;
        std::memcpy(&qbits, &m_state.q, sizeof(qbits));
        m_state.rgbaq = (color.m_word0 & 0xffu) |
            ((color.m_word0 >> 24u) & 0xff00u) |
            ((color.m_word1 & 0xffu) << 16u) |
            ((color.m_word1 >> 8u) & 0xff000000u) |
            (static_cast<uint64_t>(qbits) << 32u);
        // Packed STQ updates the Q latch, not the already written RGBAQ.
        if (coordinate != nullptr && !coordinate_first)
        {
            vertex_coordinate(*coordinate);
        }
        const auto low = position.m_word0;
        const auto high = position.m_word1;
        const auto z = static_cast<uint32_t>(high);
        vertex(static_cast<uint32_t>(low) & 0xffffu,
            static_cast<uint32_t>(low >> 32u) & 0xffffu,
            fog ? (z >> 4u) & 0xffffffu : z,
            fog ? static_cast<uint8_t>(high >> 36u) :
                static_cast<uint8_t>(m_state.fog >> 56u),
            (reg == 0x04u || reg == 0x05u) && ((high >> 47u) & 1u) == 0u);
        if (coordinate != nullptr)
        {
            ++m_vertex_triplet_stats.m_packed;
        }
        else
        {
            ++m_vertex_pair_stats.m_packed;
        }
        return true;
    }
    if (color.m_type == e_ee_gif_event_type::reglist)
    {
        m_state.rgbaq = color.m_word0;
        if (coordinate != nullptr && !coordinate_first)
        {
            vertex_coordinate(*coordinate);
        }
        const auto value = position.m_word0;
        const auto z = static_cast<uint32_t>(value >> 32u);
        vertex(static_cast<uint32_t>(value) & 0xffffu,
            static_cast<uint32_t>(value >> 16u) & 0xffffu,
            fog ? z & 0xffffffu : z,
            fog ? static_cast<uint8_t>(value >> 56u) :
                static_cast<uint8_t>(m_state.fog >> 56u),
            reg == 0x04u || reg == 0x05u);
        if (coordinate != nullptr)
        {
            ++m_vertex_triplet_stats.m_reglist;
        }
        else
        {
            ++m_vertex_pair_stats.m_reglist;
        }
        return true;
    }
    return false;
}

template<uint32_t primitive, bool packed>
void c_ee_webgpu_bridge::assemble_positions(const s_ee_gif_event* events, size_t count)
{
    // The admitted run contains no writes to these attribute latches.
    // Keep the existing queue and draw calls, including all GPU hazards.
    auto& s = m_state;
    ps2::gs::Vertex common{};
    common.r = static_cast<uint8_t>(s.rgbaq);
    common.g = static_cast<uint8_t>(s.rgbaq >> 8u);
    common.b = static_cast<uint8_t>(s.rgbaq >> 16u);
    common.a = static_cast<uint8_t>(s.rgbaq >> 24u);
    common.q = float_bits(static_cast<uint32_t>(s.rgbaq >> 32u));
    common.s = float_bits(static_cast<uint32_t>(s.st));
    common.t = float_bits(static_cast<uint32_t>(s.st >> 32u));
    common.u = static_cast<uint32_t>(s.uv) & 0x3fffu;
    common.v = static_cast<uint32_t>(s.uv >> 16u) & 0x3fffu;
    const auto fog_latch = static_cast<uint8_t>(s.fog >> 56u);
    constexpr int needed = primitive == 0u || primitive == 7u ? 1 :
        primitive == 1u || primitive == 2u || primitive == 6u ? 2 : 3;

    for (size_t i = 0u; i < count; ++i)
    {
        const auto& e = events[i];
        const auto reg = e.m_register;
        const bool fog = reg == 4u || reg == 12u;
        bool draw = reg == 4u || reg == 5u;
        if (s.count >= 3)
        {
            s.count = 2;
        }
        auto& v = s.queue[s.count++];
        v = common;
        v.x = static_cast<uint32_t>(e.m_word0) & 0xffffu;
        if constexpr (packed)
        {
            v.y = static_cast<uint32_t>(e.m_word0 >> 32u) & 0xffffu;
            const auto z = static_cast<uint32_t>(e.m_word1);
            v.z = fog ? (z >> 4u) & 0xffffffu : z;
            v.f = fog ? static_cast<uint8_t>(e.m_word1 >> 36u) : fog_latch;
            draw = draw && ((e.m_word1 >> 47u) & 1u) == 0u;
        }
        else
        {
            v.y = static_cast<uint32_t>(e.m_word0 >> 16u) & 0xffffu;
            const auto z = static_cast<uint32_t>(e.m_word0 >> 32u);
            v.z = fog ? z & 0xffffffu : z;
            v.f = fog ? static_cast<uint8_t>(e.m_word0 >> 56u) : fog_latch;
        }
        if (s.count < needed)
        {
            continue;
        }
        if constexpr (primitive != 7u)
        {
            if (draw)
            {
                ps2::gs::gpu::draw(s, s.queue, needed);
                ++m_draw_count;
            }
        }
        if constexpr (primitive == 2u)
        {
            s.queue[0] = s.queue[1];
            s.count = 1;
        }
        else if constexpr (primitive == 4u)
        {
            s.queue[0] = s.queue[1];
            s.queue[1] = s.queue[2];
            s.count = 2;
        }
        else if constexpr (primitive == 5u)
        {
            s.queue[1] = s.queue[2];
            s.count = 2;
        }
        else
        {
            s.count = 0;
        }
    }
}

size_t c_ee_webgpu_bridge::try_position_run(const s_ee_gif_event* events, size_t count)
{
    const auto type = events[0].m_type;
    if (type != e_ee_gif_event_type::packed && type != e_ee_gif_event_type::reglist)
    {
        return 0u;
    }
    constexpr size_t max_run = 64u;
    const size_t limit = std::min(count, max_run);
    size_t run = 0u;
    for (; run < limit; ++run)
    {
        const auto& e = events[run];
        const auto reg = e.m_register;
        if (e.m_type != type || (reg != 4u && reg != 5u && reg != 12u && reg != 13u))
        {
            break;
        }
    }
    if (run < 2u)
    {
        return 0u;
    }
    const auto dispatch = [&]<bool packed>()
    {
        switch (m_state.prim & 7u)
        {
        case 0u: assemble_positions<0u, packed>(events, run); break;
        case 1u: assemble_positions<1u, packed>(events, run); break;
        case 2u: assemble_positions<2u, packed>(events, run); break;
        case 3u: assemble_positions<3u, packed>(events, run); break;
        case 4u: assemble_positions<4u, packed>(events, run); break;
        case 5u: assemble_positions<5u, packed>(events, run); break;
        case 6u: assemble_positions<6u, packed>(events, run); break;
        case 7u: assemble_positions<7u, packed>(events, run); break;
        }
    };
    if (type == e_ee_gif_event_type::packed)
    {
        dispatch.template operator()<true>();
    }
    else
    {
        dispatch.template operator()<false>();
    }
    ++m_bulk_position_stats.m_runs;
    m_bulk_position_stats.m_vertices += run;
    return run;
}

void c_ee_webgpu_bridge::consume_now(
    const s_ee_gif_event* events, size_t count,
    const uint8_t* data, uint32_t qwc)
{
    ee::c_runtime_profile_scope profile_scope(ee::e_runtime_profile_id::webgpu_bridge, count);
    if (!m_ready || (events == nullptr && count != 0u) ||
        (data == nullptr && qwc != 0u))
    {
        return;
    }

    const size_t size = static_cast<size_t>(qwc) * 16u;
    for (size_t i = 0u; i < count; ++i)
    {
        const auto& e = events[i];
        if (m_bulk_positions && count - i >= 2u)
        {
            const size_t run = try_position_run(events + i, count - i);
            if (run != 0u)
            {
                i += run - 1u;
                continue;
            }
        }
        if (m_vertex_triplets && count - i >= 3u)
        {
            const auto& middle = events[i + 1u];
            const auto& position = events[i + 2u];
            // STQ/UV, RGBAQ, XYZ or RGBAQ, STQ/UV, XYZ.
            const bool color_first = e.m_register == 0x01u;
            if (try_vertex_pair(color_first ? e : middle, position,
                    color_first ? &middle : &e, !color_first))
            {
                i += 2u;
                continue;
            }
        }
        if (m_vertex_pairs && i + 1u < count && try_vertex_pair(e, events[i + 1u]))
        {
            ++i;
            continue;
        }
        switch (e.m_type)
        {
        case e_ee_gif_event_type::tag:
            m_state.q = 1.0f;
            break;
        case e_ee_gif_event_type::primitive:
            register_write(0x00u, e.m_word0);
            break;
        case e_ee_gif_event_type::packed:
            packed_write(e.m_register, e.m_word0, e.m_word1);
            break;
        case e_ee_gif_event_type::reglist:
            register_write(e.m_register, e.m_word0);
            break;
        case e_ee_gif_event_type::image:
            if (e.m_qwc != 0u && e.m_byte_offset <= size &&
                static_cast<size_t>(e.m_qwc) <=
                    (size - e.m_byte_offset) / 16u)
            {
                ps2::gs::gpu::image_data(
                    data + e.m_byte_offset, static_cast<size_t>(e.m_qwc) * 16u);
            }
            break;
        default:
            break;
        }
    }
    m_published_draw_count.store(m_draw_count, std::memory_order_release);
}

void c_ee_webgpu_bridge::committed_gif_events(
    void* user, const s_ee_gif_event* events, size_t count,
    const uint8_t* data, uint32_t qwc)
{
    if (user != nullptr)
    {
        static_cast<c_ee_webgpu_bridge*>(user)->consume(
            events, count, data, qwc);
    }
}

bool c_ee_webgpu_bridge::read_vram(void* user, uint8_t* memory, size_t bytes)
{
    auto* bridge = static_cast<c_ee_webgpu_bridge*>(user);
    const bool ok = bridge != nullptr && bridge->active() &&
        bytes == ps2::gs::kMemorySize && bridge->flush_committed() &&
        ps2::gs::gpu::download_checked(memory);
    if (ok && bridge->m_capture.active() &&
        !bridge->m_capture.boundary(e_gs_capture_record::read_vram, bytes))
    {
        std::fprintf(stderr, "GS capture stopped: size limit or I/O error\n");
    }
    return ok;
}

bool c_ee_webgpu_bridge::read_clut(void* user, uint32_t* entries, size_t count)
{
    auto* bridge = static_cast<c_ee_webgpu_bridge*>(user);
    const bool ok = bridge != nullptr && bridge->active() &&
        bridge->flush_committed() &&
        ps2::gs::gpu::read_clut_checked(entries, count);
    if (ok && bridge->m_capture.active() &&
        !bridge->m_capture.boundary(e_gs_capture_record::read_clut, count))
    {
        std::fprintf(stderr, "GS capture stopped: size limit or I/O error\n");
    }
    return ok;
}

bool c_ee_webgpu_bridge::display_dimensions(
    const s_ee_gs_display_registers& registers, uint32_t crt_mode,
    int& width, int& height)
{
    ps2::gs::gpu::DisplaySource src{};
    if (!make_display_source(registers, crt_mode, src))
    {
        return false;
    }
    width = static_cast<int>(src.width);
    height = static_cast<int>(src.height);
    return true;
}

bool c_ee_webgpu_bridge::supports_display(
    const s_ee_gs_display_registers& registers, uint32_t crt_mode) const
{
    ps2::gs::gpu::DisplaySource src{};
    return m_ready && make_display_source(registers, crt_mode, src);
}

bool c_ee_webgpu_bridge::present(
    const s_ee_gs_display_registers& registers, uint32_t crt_mode,
    uint64_t guest_field)
{
    ps2::gs::gpu::DisplaySource src{};
    if (!m_ready || !make_display_source(registers, crt_mode, src))
    {
        return false;
    }
    src.guest_field = guest_field;
    const bool ok = flush_committed() && ps2::gs::gpu::present(src);
    if (ok && m_capture.active() &&
        !m_capture.display(e_gs_capture_record::scanout, registers, crt_mode, guest_field))
    {
        std::fprintf(stderr, "GS capture stopped: size limit or I/O error\n");
    }
    return ok;
}

bool c_ee_webgpu_bridge::readback(
    const s_ee_gs_display_registers& registers, uint32_t crt_mode,
    std::vector<uint32_t>& pixels, uint32_t& width, uint32_t& height)
{
    ps2::gs::gpu::DisplaySource src{};
    const bool ok = m_ready && make_display_source(registers, crt_mode, src)
        && flush_committed() && ps2::gs::gpu::display(src, pixels, width, height);
    if (ok && m_capture.active() &&
        !m_capture.display(e_gs_capture_record::display_readback, registers, crt_mode, 0u))
    {
        std::fprintf(stderr, "GS capture stopped: size limit or I/O error\n");
    }
    return ok;
}

bool c_ee_webgpu_bridge::readback_frame(
    uint64_t frame, const s_ee_gs_display_registers& registers,
    uint32_t crt_mode, std::vector<uint32_t>& pixels,
    uint32_t& width, uint32_t& height)
{
    ps2::gs::gpu::DisplaySource src{};
    const s_ee_gs_frame_target target = decode_gs_frame_target(frame);
    if (!m_ready || !target.m_supported ||
        !make_display_source(registers, crt_mode, src))
    {
        return false;
    }
    src.fbp = target.m_base;
    src.fbw = target.m_fbw;
    src.psm = target.m_psm;
    const bool ok = flush_committed() && ps2::gs::gpu::display(src, pixels, width, height);
    if (ok && m_capture.active() &&
        !m_capture.display(e_gs_capture_record::frame_readback, registers, crt_mode, frame))
    {
        std::fprintf(stderr, "GS capture stopped: size limit or I/O error\n");
    }
    return ok;
}
} // namespace ee
