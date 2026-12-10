#pragma once

#include "ee_vu1.h"
#include "ee_vu1_region_plan.h"

#include <string>
#include <bitset>

namespace ee
{
// LLVM backend for straight-line and bounded branching integer/FMAC
// instructions. Empty IR means the entire program uses the interpreter.
// Entry ABI: VI[16], I, TPC, TOP, ITOP, VF[32][4], Q, MAC, STATUS,
// data[16384], cycles_out, last_pc_out, ACC[4], CLIP, XGKICK callback and context, P, R, EFU callback. Return 0 requests rollback/fallback.
// Stores require a staged data-memory copy before native execution.
// All pointer arguments are disjoint; Q is read/written through its pointer.
// Caller must supply initialized state with canonical VI0/VF0. The
// caller owns code identity, issue diagnostics and transactional commit.
// Native execution is opt-in; unsupported programs are interpreted.
struct s_ee_vu1_ir_program
{
    std::string m_ir;
    // Nonempty IR with zero steps denotes dynamic control flow.
    uint32_t m_steps = 0u;
    uint32_t m_cycles = 0u;
    uint32_t m_next_pc = 0u;
    bool m_writes_data = false;
    // Exact switch cases emitted by the dynamic lifter. All other PCs
    // fail before executing a guest pair. Straight-line guards use size.
    std::bitset<2048> m_reached{};
};

struct s_ee_vu1_cfg_admission
{
    std::bitset<2048> m_reached{}, m_indirect{}, m_incomplete{}, m_ambiguous_npc{},
        m_ambiguous_end{}, m_link_continuations{}, m_dead_mac{};
    uint32_t m_states = 0u, m_fixed_stalls = 0u;
    bool m_straight = false, m_graph_bounded = true, m_has_q = false, m_has_p = false,
        m_ready_admitted = false, m_state_cap = false;
    // Diagnostic plan and the subset selected by the internal SSA pilot.
    s_vu1_region_plan m_region_plan{};
    t_vu1_region_bits m_region_barriers{}, m_region_forwarded{};
};

// Internal isolated experimental mode; not exposed by the production CLI.
inline constexpr uint32_t k_vu1_region_ssa_pilot = 8192u;

s_ee_vu1_ir_program vu1_lift_straight_line_ir(
    const std::array<uint8_t, c_ee_vu1::k_memory_size>& code,
    uint32_t address, uint32_t register_pilots = 0u);
s_ee_vu1_ir_program vu1_lift_program_ir(
    const std::array<uint8_t, c_ee_vu1::k_memory_size>& code,
    uint32_t address, bool scalar_readiness = false,
    uint32_t register_pilots = 0u, s_ee_vu1_cfg_admission* admission = nullptr);
// Produce a self-describing module. Dynamic programs embed the full image;
// straight-line programs embed only reached instruction bytes.
// Empty means unsupported; no partial executable program is emitted.
std::string vu1_aot_module_ir(
    const std::array<uint8_t, c_ee_vu1::k_memory_size>& code,
    uint32_t address, bool windows_exports, bool scalar_readiness = false,
    uint32_t register_pilots = 0u, s_ee_vu1_cfg_admission* admission = nullptr);
} // namespace ee
