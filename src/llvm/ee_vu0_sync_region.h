#pragma once

#include "ee_instruction.h"
#include "ee_vu0_macro_ir.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace llvm
{
// Structural candidate only. A region never authorizes omission of a
// callback; the first instruction must retain its original synchronization.
struct s_vu0_sync_region_candidate
{
    std::size_t m_begin;
    std::size_t m_end; // exclusive
};

inline bool is_vu0_sync_region_instruction(const ee::s_ee_instruction& ins)
{
    s_vu0_ir_op op{};
    return ins.valid == ee::e_ee_valid::VALID &&
        ins.flow == ee::e_ee_flow::FLOW_NONE &&
        !ins.has_delay_slot && !ins.branch_likely && !ins.annulled &&
        (ins.pc & 3u) == 0u &&
        ins.opcode == ee::e_ee_opcode::OP_COP2 &&
        (ins.opcode_word >> 26u) == 0x12u &&
        ins.rs >= 16u && ins.rs == ((ins.opcode_word >> 21u) & 31u) &&
        decode_vu0_ir_fmac(ins.opcode_word, op) &&
        op.m_kind <= 4u && op.m_source <= 1u;
}

// Call separately for each actual guest basic block. Every block start is
// a potential host resume, so no incoming synchronization fact is accepted.
// Only adjacent FMAC instructions are candidates. Any other operation kills
// the structural fact, and a control instruction ends the scanned prefix
// before its (possibly annulled) delay slot.
inline std::vector<s_vu0_sync_region_candidate> find_vu0_sync_region_candidates(
    std::span<const ee::s_ee_instruction> block)
{
    std::vector<s_vu0_sync_region_candidate> regions;
    std::size_t begin = 0u;
    std::size_t count = 0u;
    const auto finish = [&]()
    {
        if (count >= 2u)
        {
            regions.push_back({begin, begin + count});
        }
        count = 0u;
    };

    for (std::size_t i = 0u; i < block.size(); ++i)
    {
        const auto& ins = block[i];
        if (ins.flow != ee::e_ee_flow::FLOW_NONE ||
            ins.has_delay_slot || ins.branch_likely || ins.annulled)
        {
            break;
        }
        if (!is_vu0_sync_region_instruction(ins))
        {
            finish();
            continue;
        }
        if (count != 0u)
        {
            const uint32_t previous_pc = block[i - 1u].pc;
            if (previous_pc > std::numeric_limits<uint32_t>::max() - 4u ||
                ins.pc != previous_pc + 4u)
            {
                finish();
            }
        }
        if (count == 0u)
        {
            begin = i;
        }
        ++count;
    }
    finish();
    return regions;
}
}
