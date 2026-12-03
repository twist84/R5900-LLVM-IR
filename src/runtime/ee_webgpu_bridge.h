#pragma once

// Guest-independent, native-only WebGPU mirror of committed GIF/GS events.
// Requires EE_ENABLE_WEBGPU and wgpu-native. Never determines the
// success of guest DMA, interrupts, or GIF transaction commits.

#include "ee_gif.h"
#include "ee_gs_worker.h"
#include "ee_gs_display.h"
#include "ee_gs_capture.h"
#include "ps2_webgpu/gs/gs.hpp"

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <memory>
#include <cstdint>
#include <vector>

namespace ee
{
class c_ee_webgpu_bridge
{
public:
    bool init();
    bool active() const;
    uint64_t rendered_primitives() const;
    struct s_state_write_stats
    {
        uint64_t m_candidates = 0u;
        uint64_t m_eliminated = 0u;
    };
    // Owner-thread diagnostic; read only after draining committed work.
    s_state_write_stats state_write_stats() const
    {
        return m_state_write_stats;
    }
    struct s_vertex_pair_stats
    {
        uint64_t m_packed = 0u;
        uint64_t m_reglist = 0u;
    };
    // Owner-thread diagnostic; read only after draining committed work.
    s_vertex_pair_stats vertex_pair_stats() const
    {
        return m_vertex_pair_stats;
    }
    s_vertex_pair_stats vertex_triplet_stats() const
    {
        return m_vertex_triplet_stats;
    }
    struct s_bulk_position_stats
    {
        uint64_t m_runs = 0u;
        uint64_t m_vertices = 0u;
    };
    s_bulk_position_stats bulk_position_stats() const
    {
        return m_bulk_position_stats;
    }
    // Opt-in only, after adapter and any native window are initialized.
    bool enable_async();
    bool worker_healthy() const;
    // Host-thread observation, not a guest DMA or GPU completion fence.
    bool worker_quiescent() const
    {
        return !m_host_failed && (m_worker == nullptr || m_worker->quiescent());
    }
    bool flush_committed();
    bool resize_surface(uint32_t width, uint32_t height);
    void write_worker_statistics(FILE* output) const;

    // Called only by the CPU GS transaction sink AFTER an accepted batch.
    // This is a render mirror: it has no return path to the EE/DMAC.
    void consume(
        const s_ee_gif_event* events, size_t count,
        const uint8_t* data, uint32_t qwc
    );
    static void committed_gif_events(
        void* user, const s_ee_gif_event* events, size_t count,
        const uint8_t* data, uint32_t qwc
    );

    // Guest reverse DMA: submit all preceding GS work and return a checked
    // physical VRAM image. Does not modify the CPU reference mirror.
    static bool read_vram(void* user, uint8_t* memory, size_t bytes);
    static bool read_clut(void* user, uint32_t* entries, size_t count);

    // Read-only validation against the same display-source decoder used
    // by present/readback. This does not submit any GPU work.
    static bool display_dimensions(const s_ee_gs_display_registers& registers,
        uint32_t crt_mode, int& width, int& height);
    bool supports_display(const s_ee_gs_display_registers& registers,
        uint32_t crt_mode) const;

    // Present only when the host observes a genuine guest scanout field.
    // An invalid GS display configuration cannot trigger a presentation.
    bool present(const s_ee_gs_display_registers& registers,
        uint32_t crt_mode, uint64_t guest_field = 0u);

    // GPU raster + GS display compute pass; no browser or window required.
    // A successful readback is a GPU-processed GS VRAM image, NOT proof
    // of a guest presentation/VBlank event.
    bool readback(
        const s_ee_gs_display_registers& registers, uint32_t crt_mode,
        std::vector<uint32_t>& pixels, uint32_t& width, uint32_t& height
    );

    // Read a FRAME_1/FRAME_2 drawing target directly from GPU VRAM using
    // the guest's actual DISPLAY crop. Does not alter any GS registers or
    // submit a guest present. Unsupported color formats fail closed.
    bool readback_frame(
        uint64_t frame, const s_ee_gs_display_registers& registers,
        uint32_t crt_mode, std::vector<uint32_t>& pixels,
        uint32_t& width, uint32_t& height
    );

private:
    void consume_now(const s_ee_gif_event* events, size_t count,
        const uint8_t* data, uint32_t qwc);
    template<uint32_t primitive, bool packed>
    void assemble_positions(const s_ee_gif_event* events, size_t count);
    size_t try_position_run(const s_ee_gif_event* events, size_t count);
    void vertex_coordinate(const s_ee_gif_event& coordinate);
    bool try_vertex_pair(const s_ee_gif_event& color, const s_ee_gif_event& position,
        const s_ee_gif_event* coordinate = nullptr, bool coordinate_first = false);
    void refresh_clut(uint64_t tex0);
    void register_write(uint32_t reg, uint64_t value);
    void packed_write(uint32_t reg, uint64_t low, uint64_t high);
    void vertex(uint32_t x, uint32_t y, uint32_t z, uint8_t f, bool draw);
    void kick(bool draw);
    bool m_ready = false;
    bool m_packed_direct = false;
    bool m_vertex_pairs = false;
    s_vertex_pair_stats m_vertex_pair_stats{};
    bool m_bulk_positions = false;
    s_bulk_position_stats m_bulk_position_stats{};
    bool m_vertex_triplets = false;
    s_vertex_pair_stats m_vertex_triplet_stats{};
    bool m_state_write_reuse = false;
    s_state_write_stats m_state_write_stats{};
    uint64_t m_draw_count = 0u;
    std::atomic<uint64_t> m_published_draw_count{0u};
    bool m_host_failed = false;
    uint32_t m_surface_width = 0u;
    uint32_t m_surface_height = 0u;
    uint64_t m_oversized_batches = 0u;
    uint32_t m_clut_cbp0 = 0xffffffffu;
    uint32_t m_clut_cbp1 = 0xffffffffu;
    ps2::gs::State m_state{};
    c_ee_gs_capture_writer m_capture;
    // Last member: joins before renderer state is destroyed.
    std::unique_ptr<c_ee_gs_worker> m_worker;
};
}
