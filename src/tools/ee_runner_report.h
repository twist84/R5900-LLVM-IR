#pragma once

#include "ee_runtime.h"
#include "ee_hot_loop_diagnostics.h"
#include "ee_hw_bus.h"
#include "ee_vsync_flags.h"
#include "ee_gs.h"
#include "ee_gif.h"
#include "ee_vif1.h"
#include "ee_gs_presentation_probe.h"
#include "ee_sdbz_dma_wait_probe.h"
#include "ee_sdbz_pad_return_probe.h"
#include "ee_sdbz_spawn_probe.h"
#include "elf_loader.h"
#include "iop_guest_fault_probe.h"
#include "iop_kernel.h"

#include <cstdint>
#include <vector>

namespace ee::runner_detail
{
inline constexpr uint32_t k_report_history_limit = 64u;

struct s_syscall_sample
{
    uint64_t m_dispatch = 0;
    uint32_t m_service = 0;
    uint32_t m_handler = 0;
    uint32_t m_resume = 0;
    uint32_t m_a0 = 0;
    uint32_t m_a1 = 0;
    uint32_t m_a2 = 0;
    uint32_t m_a3 = 0;
    uint32_t m_v0 = 0;
    bool m_returned = false;
};

struct s_dispatch_sample
{
    uint64_t m_index = 0;
    uint32_t m_from = 0;
    uint32_t m_to = 0;
    uint32_t m_reason = 0;
    uint32_t m_status = 0;
    // Read-only register snapshots at native dispatch boundaries.
    // These are not per-instruction values inside a translated function.
    uint32_t m_s0_before = 0;
    uint32_t m_s0_after = 0;
    uint32_t m_s1_before = 0;
    uint32_t m_s1_after = 0;
    uint32_t m_s2_before = 0;
    uint32_t m_s2_after = 0;
};

const char* exit_name(uint32_t reason);
const char* ee_cycle_source_name(ee::e_ee_cycle_source source);

bool write_report(
    const char* path,
    const ee::elf_loader& image,
    const ee::s_ee_cpu_state& cpu,
    uint32_t entry,
    uint64_t dispatched,
    uint64_t instruction_attempts,
    const ee::s_ee_runtime& runtime,
    ee::c_ee_hw_bus& hardware,
    const ee::c_ee_vsync_flags& vsync_flags,
    uint32_t reason,
    uint32_t status,
    const ee::c_bounded_diagnostic_history<s_dispatch_sample, k_report_history_limit>& history,
    const std::vector<s_syscall_sample>& syscall_history,
    const ee::s_ee_gs_state& gs,
    const ee::c_ee_gif_path3& gif_path1,
    const ee::c_ee_gif_path3& gif_path2,
    const ee::c_ee_gif_path3& gif_path3,
    const ee::c_ee_vif1& vif1,
    const ee::c_ee_gs_presentation_probe& graphics_probe,
    const iop::c_iop_guest_fault_probe& iop_fault_probe,
    const iop::c_kernel* guest_iop_kernel,
    const ee::c_ee_sdbz_dma_wait_probe& dma_wait_probe,
    const ee::c_ee_sdbz_pad_return_probe& pad_return_probe,
    const ee::c_ee_sdbz_spawn_probe& spawn_probe,
    const ee::c_ee_dispatch_hotspots& hotspots,
    bool in_progress
);
}
