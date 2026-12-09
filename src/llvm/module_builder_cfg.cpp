#include "module_builder.h"
#include "ee_opcode.h"
#include "ee_native_root_ir.h"
#include "ee_native_add_ir.h"
#include "ee_cop1_mul_ir.h"
#include "ee_fmac_approx_ir.h"
#include "ee_vu_fmac_ir.h"
#include "../runtime/ee_vu_fmac4_ir.h"
#include "ee_vu0_macro_ir.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace llvm
{
// ---- Block reads/writes (computed from actual instructions) ----

static std::set<uint8_t> block_written(const std::vector<ee::s_ee_instruction>& block)
{
    std::set<uint8_t> w;
    using ee::e_ee_opcode;
    for (const auto& ins : block)
    {
        if (ins.valid != ee::e_ee_valid::VALID) continue;
        switch (ins.opcode)
        {
        case e_ee_opcode::OP_JAL:
            w.insert(31);
            break;
        case e_ee_opcode::OP_REGIMM:
            // BLTZAL/BGEZAL and their likely forms always write $ra = PC+8.
            if (ins.rt >= 0x10 && ins.rt <= 0x13)
                w.insert(31);
            break;
        case e_ee_opcode::OP_ADDI:
        case e_ee_opcode::OP_ADDIU:
        case e_ee_opcode::OP_DADDI:
        case e_ee_opcode::OP_DADDIU:
        case e_ee_opcode::OP_ANDI:
        case ee::e_ee_opcode::OP_ORI:
        case ee::e_ee_opcode::OP_XORI:
        case ee::e_ee_opcode::OP_LUI:
        case ee::e_ee_opcode::OP_SLTI:
        case ee::e_ee_opcode::OP_SLTIU:
        case ee::e_ee_opcode::OP_LB:
        case ee::e_ee_opcode::OP_LH:
        case ee::e_ee_opcode::OP_LBU:
        case ee::e_ee_opcode::OP_LHU:
        case ee::e_ee_opcode::OP_LW:
        case ee::e_ee_opcode::OP_LWU:
        case ee::e_ee_opcode::OP_LD:
        case ee::e_ee_opcode::OP_LQ:
        case ee::e_ee_opcode::OP_LWL:
        case ee::e_ee_opcode::OP_LWR:
        case ee::e_ee_opcode::OP_LDL:
        case ee::e_ee_opcode::OP_LDR:
            if (ins.rt != 0) w.insert(ins.rt);
            break;
        case e_ee_opcode::OP_SPECIAL:
            switch (static_cast<e_ee_opcode>(ins.funct))
            {
            case e_ee_opcode::FUNCT_MFHI:
            case e_ee_opcode::FUNCT_MFLO:
            case e_ee_opcode::FUNCT_MFSA:
                if (ins.rd != 0) w.insert(ins.rd);
                break;
            case e_ee_opcode::FUNCT_JALR:
                if (ins.rd != 0) w.insert(ins.rd);
                break;
            case e_ee_opcode::FUNCT_ADD:
            case e_ee_opcode::FUNCT_ADDU:
            case e_ee_opcode::FUNCT_SUB:
            case e_ee_opcode::FUNCT_SUBU:
            case e_ee_opcode::FUNCT_DADD:
            case e_ee_opcode::FUNCT_DADDU:
            case e_ee_opcode::FUNCT_DSUB:
            case e_ee_opcode::FUNCT_DSUBU:
            case e_ee_opcode::FUNCT_DSLL:
            case e_ee_opcode::FUNCT_DSRL:
            case e_ee_opcode::FUNCT_DSRA:
            case e_ee_opcode::FUNCT_DSLL32:
            case e_ee_opcode::FUNCT_DSRL32:
            case e_ee_opcode::FUNCT_DSRA32:
            case e_ee_opcode::FUNCT_DSLLV:
            case e_ee_opcode::FUNCT_DSRLV:
            case e_ee_opcode::FUNCT_DSRAV:
            case e_ee_opcode::FUNCT_SRAV:
            case e_ee_opcode::FUNCT_MOVZ:
            case e_ee_opcode::FUNCT_MOVN:
            case e_ee_opcode::FUNCT_AND:
            case e_ee_opcode::FUNCT_OR:
            case e_ee_opcode::FUNCT_XOR:
            case e_ee_opcode::FUNCT_NOR:
            case e_ee_opcode::FUNCT_SLT:
            case e_ee_opcode::FUNCT_SLTU:
            case e_ee_opcode::FUNCT_SLL:
            case e_ee_opcode::FUNCT_SRL:
            case e_ee_opcode::FUNCT_SRA:
            case e_ee_opcode::FUNCT_ROTR:
            case e_ee_opcode::FUNCT_ROTRV:
                if (ins.rd != 0) w.insert(ins.rd);
                break;
            default:
                break;
            }
            break;
        case e_ee_opcode::OP_COP0:
            if (ins.rs == static_cast<uint8_t>(e_ee_opcode::COP0_MFC0) && ins.rt != 0) w.insert(ins.rt);
            break;
        case e_ee_opcode::OP_COP1:
            if ((ins.rs == static_cast<uint8_t>(e_ee_opcode::COP1_MFC1) ||
                 ins.rs == static_cast<uint8_t>(e_ee_opcode::COP1_CFC1)) &&
                ins.rt != 0)
            {
                w.insert(ins.rt);
            }
            break;
        case e_ee_opcode::OP_COP2:
            if ((ins.rs == static_cast<uint8_t>(e_ee_opcode::COP2_QMFC2) ||
                 ins.rs == static_cast<uint8_t>(e_ee_opcode::COP2_CFC2)) &&
                ins.rt != 0)
            {
                w.insert(ins.rt);
            }
            break;
        case e_ee_opcode::OP_MMI:
            switch (ins.funct)
            {
            case 0x10: // MFHI1: rd = HI1
            case 0x12: // MFLO1: rd = LO1
                if (ins.rd != 0) w.insert(ins.rd);
                break;
            case 0x11: // MTHI1: HI1 = rs
            case 0x13: // MTLO1: LO1 = rs
            case 0x31: // PMTHL: updates HI/LO, never rd
            case 0x1a: // DIV1: writes HI1/LO1, not rd
            case 0x1b: // DIVU1: writes HI1/LO1, not rd
                break;
            default: // packed MMI operations usually write rd
                // Divides and MMI3 full-bank transfers have no rd write.
                if ((ins.funct == 0x09 || ins.funct == 0x29) &&
                    (ins.sa == 0x0d ||
                     (ins.funct == 0x29 &&
                      (ins.sa == 0x08 || ins.sa == 0x09))))
                {
                    break;
                }
                if (ins.rd != 0) w.insert(ins.rd);
                break;
            }
            break;
        default:
            break;
        }
    }
    return w;
}

static std::set<uint8_t> block_read_before_write(const std::vector<ee::s_ee_instruction>& block)
{
    std::set<uint8_t> result;
    std::set<uint8_t> written_so_far;
    auto consider_read = [&](uint8_t r) {
        if (r != 0 && written_so_far.count(r) == 0) result.insert(r);
    };
    using ee::e_ee_opcode;
    for (const auto& ins : block)
    {
        if (ins.valid != ee::e_ee_valid::VALID) continue;
        switch (ins.opcode)
        {
        case e_ee_opcode::OP_JAL:
            written_so_far.insert(31);
            break;
        case e_ee_opcode::OP_ADDIU:
        case e_ee_opcode::OP_DADDIU:
        case e_ee_opcode::OP_ANDI:
        case e_ee_opcode::OP_ORI:
        case e_ee_opcode::OP_XORI:
        case e_ee_opcode::OP_LUI:
        case e_ee_opcode::OP_SLTI:
        case e_ee_opcode::OP_SLTIU:
        case e_ee_opcode::OP_LB:
        case e_ee_opcode::OP_LH:
        case e_ee_opcode::OP_LBU:
        case e_ee_opcode::OP_LHU:
        case e_ee_opcode::OP_LW:
        case e_ee_opcode::OP_LWU:
        case e_ee_opcode::OP_LD:
        case e_ee_opcode::OP_LQ:
        case e_ee_opcode::OP_LWL:
        case e_ee_opcode::OP_LWR:
        case e_ee_opcode::OP_LDL:
        case e_ee_opcode::OP_LDR:
            consider_read(ins.rs);
            if (ins.rt != 0)
            {
                // A partial load must merge with the current destination.
                if (ins.opcode == e_ee_opcode::OP_LWL ||
                    ins.opcode == e_ee_opcode::OP_LWR ||
                    ins.opcode == e_ee_opcode::OP_LDL ||
                    ins.opcode == e_ee_opcode::OP_LDR)
                {
                    consider_read(ins.rt);
                }
                written_so_far.insert(ins.rt);
            }
            break;
        case e_ee_opcode::OP_SW:
        case e_ee_opcode::OP_SB:
        case e_ee_opcode::OP_SH:
        case e_ee_opcode::OP_SD:
        case e_ee_opcode::OP_SQ:
        case e_ee_opcode::OP_SWL:
        case e_ee_opcode::OP_SDL:
        case e_ee_opcode::OP_SWR:
        case e_ee_opcode::OP_SDR:
            consider_read(ins.rs);
            consider_read(ins.rt);
            break;
        case e_ee_opcode::OP_LWC1:
        case e_ee_opcode::OP_SWC1:
        case e_ee_opcode::OP_LQC2:
        case e_ee_opcode::OP_SQC2:
            // These transfers read a GPR address base but have no GPR result.
            consider_read(ins.rs);
            break;
        case e_ee_opcode::OP_SPECIAL:
            switch (static_cast<e_ee_opcode>(ins.funct))
            {
            case e_ee_opcode::FUNCT_MFHI:
            case e_ee_opcode::FUNCT_MFLO:
                break;
            case e_ee_opcode::FUNCT_MFSA:
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            case e_ee_opcode::FUNCT_MTSA:
                consider_read(ins.rs);
                break;
            case e_ee_opcode::FUNCT_MTHI:
            case e_ee_opcode::FUNCT_MTLO:
            case e_ee_opcode::FUNCT_MULT:
            case e_ee_opcode::FUNCT_MULTU:
            case e_ee_opcode::FUNCT_DIV:
            case e_ee_opcode::FUNCT_DIVU:
                consider_read(ins.rs);
                consider_read(ins.rt);
                break;
            case e_ee_opcode::FUNCT_JR:
                consider_read(ins.rs);
                break;
            case e_ee_opcode::FUNCT_JALR:
                consider_read(ins.rs);
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            case e_ee_opcode::FUNCT_DSLLV:
            case e_ee_opcode::FUNCT_DSRLV:
            case e_ee_opcode::FUNCT_DSRAV:
                consider_read(ins.rs);
                [[fallthrough]];
            case e_ee_opcode::FUNCT_DSLL:
            case e_ee_opcode::FUNCT_DSRL:
            case e_ee_opcode::FUNCT_DSRA:
            case e_ee_opcode::FUNCT_DSLL32:
            case e_ee_opcode::FUNCT_DSRL32:
            case e_ee_opcode::FUNCT_DSRA32:
                // Doubleword shifts read rt and preserve the upper half of rd.
                consider_read(ins.rt);
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            case e_ee_opcode::FUNCT_SRAV:
                consider_read(ins.rs);
                consider_read(ins.rt);
                if (ins.rd != 0)
                {
                    written_so_far.insert(ins.rd);
                }
                break;
            case e_ee_opcode::FUNCT_MOVZ:
            case e_ee_opcode::FUNCT_MOVN:
                // Conditional register moves preserve rd when their predicate
                // is false, so the old destination is an architectural input.
                consider_read(ins.rs);
                consider_read(ins.rt);
                consider_read(ins.rd);
                if (ins.rd != 0)
                {
                    written_so_far.insert(ins.rd);
                }
                break;
            case e_ee_opcode::FUNCT_DADD:
            case e_ee_opcode::FUNCT_DADDU:
            case e_ee_opcode::FUNCT_DSUB:
            case e_ee_opcode::FUNCT_DSUBU:
                // Scalar doubleword results preserve the upper 64 bits of rd.
                consider_read(ins.rs);
                consider_read(ins.rt);
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            case e_ee_opcode::FUNCT_ADD:
            case e_ee_opcode::FUNCT_ADDU:
            case e_ee_opcode::FUNCT_SUB:
            case e_ee_opcode::FUNCT_SUBU:
            case e_ee_opcode::FUNCT_AND:
            case e_ee_opcode::FUNCT_OR:
            case e_ee_opcode::FUNCT_XOR:
            case e_ee_opcode::FUNCT_NOR:
            case e_ee_opcode::FUNCT_SLT:
            case e_ee_opcode::FUNCT_SLTU:
            case e_ee_opcode::FUNCT_SLL:
            case e_ee_opcode::FUNCT_SRL:
            case e_ee_opcode::FUNCT_SRA:
            case e_ee_opcode::FUNCT_ROTR:
            case e_ee_opcode::FUNCT_ROTRV:
                consider_read(ins.rs);
                consider_read(ins.rt);
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            default:
                break;
            }
            break;
        case e_ee_opcode::OP_BEQ:
        case e_ee_opcode::OP_BNE:
        case e_ee_opcode::OP_BEQL:
        case e_ee_opcode::OP_BNEL:
            consider_read(ins.rs);
            consider_read(ins.rt);
            break;
        case e_ee_opcode::OP_BLEZ:
        case e_ee_opcode::OP_BGTZ:
        case e_ee_opcode::OP_BLEZL:
        case e_ee_opcode::OP_BGTZL:
            consider_read(ins.rs);
            break;
        case e_ee_opcode::OP_REGIMM:
            consider_read(ins.rs);
            // The link is architecturally written before the delay slot, so
            // later reads of $ra in this same block must see the new value.
            if (ins.rt >= 0x10 && ins.rt <= 0x13)
                written_so_far.insert(31);
            break;
        case e_ee_opcode::OP_ADDI:
        case e_ee_opcode::OP_DADDI:
            consider_read(ins.rs);
            if (ins.rt != 0) written_so_far.insert(ins.rt);
            break;
        case e_ee_opcode::OP_COP0:
            if (ins.rs == static_cast<uint8_t>(e_ee_opcode::COP0_MTC0)) consider_read(ins.rt);
            break;
        case e_ee_opcode::OP_COP1:
            if (ins.rs == static_cast<uint8_t>(e_ee_opcode::COP1_MTC1) ||
                ins.rs == static_cast<uint8_t>(e_ee_opcode::COP1_CTC1))
            {
                consider_read(ins.rt);
            }
            if (ins.rs == static_cast<uint8_t>(e_ee_opcode::COP1_LWC1)) {
                consider_read(ins.rs);
                if (ins.rt != 0) written_so_far.insert(ins.rt);
            }
            if (ins.rs == static_cast<uint8_t>(e_ee_opcode::COP1_SWC1)) {
                consider_read(ins.rs);
                consider_read(ins.rt);
            }
            break;
        case e_ee_opcode::OP_COP2:
            if (ins.rs == static_cast<uint8_t>(e_ee_opcode::COP2_QMTC2) ||
                ins.rs == static_cast<uint8_t>(e_ee_opcode::COP2_CTC2))
            {
                consider_read(ins.rt);
            }
            break;
        case e_ee_opcode::OP_MMI:
            switch (ins.funct)
            {
            case 0x04: // PLZCW updates only rd's low doubleword.
                consider_read(ins.rs);
                consider_read(ins.rd); // preserve previous upper 64 bits
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            case 0x10: // MFHI1: rd = HI1
            case 0x12: // MFLO1: rd = LO1
            case 0x30: // PMFHL: writes all 128 bits of rd
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            case 0x31: // PMTHL: only reads rs; no GPR destination
                consider_read(ins.rs);
                break;
            case 0x11: // MTHI1: HI1 = rs
            case 0x13: // MTLO1: LO1 = rs
            case 0x1a: // DIV1
            case 0x1b: // DIVU1
                consider_read(ins.rs);
                consider_read(ins.rt);
                break;
            case 0x09: // MMI2: PMFHI / PMFLO / PMULTW / PDIVW
            case 0x29: // MMI3: PMTHI / PMTLO / PMULTUW / PDIVUW
                if (ins.sa == 0x08 || ins.sa == 0x09)
                {
                    if (ins.funct == 0x29)
                    {
                        consider_read(ins.rs);
                    }
                    else if (ins.rd != 0)
                    {
                        written_so_far.insert(ins.rd);
                    }
                    break;
                }
                if (ins.sa == 0x0d) // PDIV* never writes rd
                {
                    consider_read(ins.rs);
                    consider_read(ins.rt);
                    break;
                }
                [[fallthrough]];
            default: // packed MMI operations read rs/rt and write rd
                consider_read(ins.rs);
                consider_read(ins.rt);
                if (ins.rd != 0) written_so_far.insert(ins.rd);
                break;
            }
            break;
        default:
            break;
        }
    }
    return result;
}

void module_builder::emit_function(const std::vector<ee::s_ee_instruction>& insns,
                                   uint32_t entry_pc, const char* func_name)
{
    using ee::e_ee_opcode;
    header();
    declare_memory_helpers();

    std::map<uint32_t, ee::s_ee_instruction> linear_insn_map;
    for (const auto& ins : insns)
    {
        linear_insn_map.emplace(ins.pc, ins);
    }
    std::vector<std::vector<ee::s_ee_instruction>> blocks;
    std::vector<ee::s_ee_instruction> cur;

    // A branch may target an instruction in the middle of the linear input
    // sequence. Split there so every intra-function branch has a real LLVM
    // basic-block label instead of branching into the middle of another block.
    std::set<uint32_t> branch_targets;
    for (const auto& ins : insns)
    {
        if (ins.branch_target != 0)
            branch_targets.insert(ins.branch_target);
        if (ins.jump_target != 0)
            branch_targets.insert(ins.jump_target);
    }

    for (size_t i = 0; i < insns.size(); ++i)
    {
        const auto& ins = insns[i];

        if (!cur.empty() && branch_targets.count(ins.pc) != 0)
        {
            blocks.push_back(std::move(cur));
            cur.clear();
        }

        cur.push_back(ins);   // unsupported ones are kept: emit_insn makes an explicit exit
        const bool ends_block = (ins.flow != ee::e_ee_flow::FLOW_NONE);
        const bool last = (i + 1 == insns.size());
        if (ends_block)
        {
            // A control transfer and its delay slot are one indivisible block.
            if (ins.has_delay_slot && i + 1 < insns.size())
            {
                cur.push_back(insns[i + 1]);
                ++i;
            }
            blocks.push_back(std::move(cur));
            cur.clear();
        }
        else if (last)
        {
            blocks.push_back(std::move(cur));
            cur.clear();
        }
    }

    // Conservative liveness: all touched regs are live-in at block 0,
    // all touched regs are live-out at every block.
    std::set<uint8_t> touched;
    for (const auto& ins : insns)
    {
        if (ins.valid != ee::e_ee_valid::VALID) continue;
        switch (ins.opcode)
        {
        case ee::e_ee_opcode::OP_ADDIU:
        case ee::e_ee_opcode::OP_DADDIU:
        case ee::e_ee_opcode::OP_ANDI:
        case ee::e_ee_opcode::OP_ORI:
        case ee::e_ee_opcode::OP_XORI:
        case ee::e_ee_opcode::OP_LUI:
        case ee::e_ee_opcode::OP_SLTI:
        case ee::e_ee_opcode::OP_SLTIU:
        case ee::e_ee_opcode::OP_LB:
        case ee::e_ee_opcode::OP_LH:
        case ee::e_ee_opcode::OP_LBU:
        case e_ee_opcode::OP_LHU:
        case e_ee_opcode::OP_LW:
        case e_ee_opcode::OP_LWU:
        case e_ee_opcode::OP_LD:
        case e_ee_opcode::OP_LQ:
        case e_ee_opcode::OP_LWL:
        case e_ee_opcode::OP_LWR:
        case e_ee_opcode::OP_LDL:
        case e_ee_opcode::OP_LDR:
            touched.insert(ins.rt);
            if (ins.rs != 0) touched.insert(ins.rs);
            break;
        case e_ee_opcode::OP_SW:
        case e_ee_opcode::OP_SB:
        case e_ee_opcode::OP_SH:
        case e_ee_opcode::OP_SD:
        case e_ee_opcode::OP_SQ:
        case e_ee_opcode::OP_SWL:
        case e_ee_opcode::OP_SDL:
        case e_ee_opcode::OP_SWR:
        case e_ee_opcode::OP_SDR:
            if (ins.rs != 0) touched.insert(ins.rs);
            touched.insert(ins.rt);
            break;
        case e_ee_opcode::OP_LWC1:
        case e_ee_opcode::OP_SWC1:
        case e_ee_opcode::OP_LQC2:
        case e_ee_opcode::OP_SQC2:
            if (ins.rs != 0)
            {
                touched.insert(ins.rs);
            }
            break;
        case e_ee_opcode::OP_SPECIAL:
            switch (static_cast<ee::e_ee_opcode>(ins.funct))
            {
            case e_ee_opcode::FUNCT_JR:
                if (ins.rs != 0) touched.insert(ins.rs);
                break;
            case e_ee_opcode::FUNCT_JALR:
                if (ins.rs != 0) touched.insert(ins.rs);
                if (ins.rd != 0) touched.insert(ins.rd);
                break;
            default:
                if (ins.rd != 0) touched.insert(ins.rd);
                if (ins.rs != 0) touched.insert(ins.rs);
                if (ins.rt != 0) touched.insert(ins.rt);
                break;
            }
            break;
        case e_ee_opcode::OP_REGIMM:
        case e_ee_opcode::OP_ADDI:
            if (ins.rs != 0) touched.insert(ins.rs);
            touched.insert(ins.rt);
            break;
        case e_ee_opcode::OP_COP2:
            if (ins.rt != 0) touched.insert(ins.rt);
            break;
        default:
            break;
        }
    }
    touched.insert(31);

    begin_function(func_name);

    if (!blocks.empty() && !blocks[0].empty())
        m_out += "  br label %" + block_label(blocks[0][0].pc) + "\n";
    else
        m_out += "  br label %" + block_label(0) + "\n";

    std::set<uint32_t> defined_pcs;
    std::set<uint32_t> referenced_pcs;
    for (size_t b = 0; b < blocks.size(); ++b)
    {
        if (blocks[b].empty())
            continue;
        defined_pcs.insert(blocks[b][0].pc);
        if (b + 1 < blocks.size() && !blocks[b + 1].empty())
            referenced_pcs.insert(blocks[b + 1][0].pc);
        for (const auto& ins : blocks[b])
        {
            if (ins.branch_target != 0)
                referenced_pcs.insert(ins.branch_target);
            if (ins.jump_target != 0)
                referenced_pcs.insert(ins.jump_target);
            if (ins.has_delay_slot)
                referenced_pcs.insert(ins.pc + 8);
        }
    }

    for (size_t b = 0; b < blocks.size(); ++b)
    {
        const uint32_t fallthrough_pc =
            (b + 1 < blocks.size() && !blocks[b + 1].empty())
                ? blocks[b + 1][0].pc : 0;
        emit_block(blocks[b], b == blocks.size() - 1, entry_pc,
                   touched, touched, fallthrough_pc, b == blocks.size() - 1,
                   false, &linear_insn_map);
    }

    // A direct target outside this emitted function is a dispatcher exit, not
    // an undefined LLVM label. Preserve the guest PC for the host dispatcher.
    for (uint32_t pc : referenced_pcs)
    {
        if (pc == 0 || defined_pcs.count(pc) != 0)
            continue;
        m_out += block_label(pc) + ":\n";
        std::string pc_ptr = state_field(6);
        m_out += "  store i32 " + std::to_string(pc) + ", ptr " + pc_ptr + "\n";
        std::string exit_ptr = state_field(7);
        m_out += "  store i32 3, ptr " + exit_ptr + "\n";
        m_out += "  ret i32 3\n";
    }

    m_out += block_label(0);
    m_out += ":\n";
    m_out += "  ret i32 0\n";
    m_out += "\n";
    end_function();

    if (m_out.find("call i32 @ee_vu0_ir_fmac(") != std::string::npos ||
        m_out.find("call i32 @ee_vu0_ir_q(") != std::string::npos ||
        m_out.find("call i32 @ee_vu0_ir_misc(") != std::string::npos)
    {
        append_vu0_macro_ir(m_out, (m_execution_pilots & 2u) != 0u);
        append_selected_vu_fmac_ir(m_out);
        append_selected_vu_fmac4_with_add_ir(m_out);
        m_out += k_vu_q_status_ir;
        m_out += k_vu_fixed_ir;
    }
    if (m_out.find("call i32 @ee_cop1_rsqrt_bits(") != std::string::npos ||
        m_out.find("call i32 @ee_cop1_radix_quotient(") != std::string::npos ||
        m_out.find("call i32 @ee_cop1_radix_root(") != std::string::npos)
    {
        append_selected_cop1_root_ir(m_out);
    }
    if (m_out.find("@ee_cop1_mac_bits(") != std::string::npos)
    {
        append_selected_cop1_mac_ir(m_out);
    }
    if (m_out.find("@ee_cop1_add_bits(") != std::string::npos ||
        m_out.find("@ee_native_add_bits(") != std::string::npos)
    {
        append_selected_cop1_add_ir(m_out);
    }
    if (m_out.find("@ee_cop1_mul_bits(") != std::string::npos)
    {
        append_selected_cop1_mul_ir(m_out);
    }
    m_ctx.ir(optimize_ir(m_out, m_opt_level));
  }

void module_builder::emit_function_cfg(const ee::s_ee_function& fn,
                                       const std::map<uint32_t, ee::s_ee_instruction>& insn_map,
                                       const char* func_name)
{
    using ee::e_ee_opcode;
    header();
    declare_memory_helpers();

    // Compute written/rbw per block. block_killed_map is the must-write set
    // used by liveness: a branch-likely delay slot executes only when the
    // branch is taken, so its writes cannot kill a register that the
    // not-taken successor still reads (SDBZ 0x166410 BEQL with delay slot
    // "ld s0,0(sp)" otherwise dropped the preceding "lw s0" result).
    std::map<uint32_t, std::set<uint8_t>> block_written_map, block_rbw_map;
    std::map<uint32_t, std::set<uint8_t>> block_killed_map;
    std::vector<std::vector<ee::s_ee_instruction>> block_insns_vec;
    for (const auto& bb : fn.blocks)
    {
        std::vector<ee::s_ee_instruction> insns;
        for (uint32_t pc = bb.start_pc; pc < bb.end_pc; pc += 4)
        {
            auto it = insn_map.find(pc);
            if (it != insn_map.end()) insns.push_back(it->second);
        }
        block_insns_vec.push_back(insns);
        block_written_map[bb.start_pc] = block_written(insns);
        if (insns.size() >= 2u && insns[insns.size() - 2u].branch_likely &&
            insns[insns.size() - 2u].has_delay_slot)
        {
            const std::vector<ee::s_ee_instruction> unconditional(
                insns.begin(), insns.end() - 1);
            block_killed_map[bb.start_pc] = block_written(unconditional);
        }
        else
        {
            block_killed_map[bb.start_pc] = block_written_map[bb.start_pc];
        }
        std::set<uint8_t> rbw = block_read_before_write(insns);
        // A branch pair may consume an instruction outside its CFG block.
        // Preserve all incoming registers across this uncommon edge.
        if (insns.size() >= 2u &&
            insns[insns.size() - 2u].has_delay_slot &&
            insns.back().has_delay_slot)
        {
            for (uint8_t reg = 1u; reg < 32u; ++reg)
            {
                rbw.insert(reg);
            }
        }
        // The V0 write trace observes the pre-write SSA value even for an
        // instruction which otherwise kills V0 on entry to the block.
        // Keep that old value live across predecessors whenever this block
        // may write V0; this only strengthens dataflow, not guest semantics.
        if (block_written_map[bb.start_pc].count(2u) != 0u)
        {
            rbw.insert(2u);
        }
        // The diagnostic store hook observes SP/FP/RA via SSA at the guest
        // instruction. Account for these extra reads in predecessor liveness,
        // otherwise a predecessor could discard a dirty register before this
        // block even though the trace needs its actual architectural value.
        for (const auto& ins : insns)
        {
            if (ins.valid != ee::e_ee_valid::VALID)
            {
                continue;
            }
            // A precise EX_Ov/EX_Tr handler can inspect every incoming
            // register, including values not read by the trapping opcode.
            const bool signed_immediate =
                ins.opcode == e_ee_opcode::OP_ADDI ||
                ins.opcode == e_ee_opcode::OP_DADDI;
            const bool regimm_trap =
                ins.opcode == e_ee_opcode::OP_REGIMM &&
                (ins.rt == 0x08 || ins.rt == 0x09 ||
                 ins.rt == 0x0a || ins.rt == 0x0b ||
                 ins.rt == 0x0c || ins.rt == 0x0e);
            const bool special_fault =
                ins.opcode == e_ee_opcode::OP_SPECIAL &&
                (ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_ADD) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_SUB) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_DADD) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_DSUB) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_TGE) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_TGEU) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_TLT) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_TLTU) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_TEQ) ||
                 ins.funct == static_cast<uint8_t>(e_ee_opcode::FUNCT_TNE));
            if (signed_immediate || regimm_trap || special_fault)
            {
                for (uint8_t reg = 1; reg < 32; ++reg)
                {
                    rbw.insert(reg);
                }
            }
            switch (ins.opcode)
            {
            case e_ee_opcode::OP_SB:
            case e_ee_opcode::OP_SH:
            case e_ee_opcode::OP_SW:
            case e_ee_opcode::OP_SD:
            case e_ee_opcode::OP_SQ:
            case e_ee_opcode::OP_SWL:
            case e_ee_opcode::OP_SWR:
            case e_ee_opcode::OP_SDL:
            case e_ee_opcode::OP_SDR:
            case e_ee_opcode::OP_SWC1:
            case e_ee_opcode::OP_SQC2:
                rbw.insert(29u);
                rbw.insert(30u);
                rbw.insert(31u);
                break;
            default:
                break;
            }
        }
        block_rbw_map[bb.start_pc] = rbw;
    }

    // Initialize liveness. Every architectural GPR is observable at a
    // dispatcher/return/exception boundary, even when no later translated
    // instruction in this function reads it. Seed those outgoing edges with
    // all GPRs, then let ordinary backwards liveness carry the requirement to
    // earlier blocks. Without this, a final MFHI1/MFLO1 (or any cached scalar
    // write) can be discarded as dead before the host sees CPU state.
    std::map<uint32_t, std::set<uint8_t>> live_in, live_out;
    std::set<uint32_t> block_pcs;
    std::set<uint8_t> all_arch_gprs;
    for (uint8_t r = 1; r < 32; ++r)
        all_arch_gprs.insert(r);
    for (const auto& bb : fn.blocks)
        block_pcs.insert(bb.start_pc);

    // Only already-discovered backwards intra-function edges need a
    // loop guard. We guard their destination headers so delay slots
    // have fully committed before the watchdog can stop execution.
    std::set<uint32_t> loop_headers;
    for (const auto& bb : fn.blocks)
    {
        for (const uint32_t successor : bb.successors)
        {
            if (successor <= bb.start_pc && block_pcs.count(successor) != 0u)
            {
                loop_headers.insert(successor);
            }
        }
    }

    std::set<uint32_t> dispatch_exit_blocks;
    for (size_t i = 0; i < fn.blocks.size(); ++i)
    {
        const auto& bb = fn.blocks[i];
        const auto& insns = block_insns_vec[i];
        const ee::s_ee_instruction* control = nullptr;
        for (auto it = insns.rbegin(); it != insns.rend(); ++it)
        {
            if (it->flow != ee::e_ee_flow::FLOW_NONE)
            {
                control = &*it;
                break;
            }
        }

        bool exits_to_dispatcher = bb.is_terminator;
        if (control != nullptr)
        {
            switch (control->flow)
            {
            case ee::e_ee_flow::FLOW_BRANCH:
            case ee::e_ee_flow::FLOW_BRANCH_LIKELY:
                exits_to_dispatcher = exits_to_dispatcher ||
                    block_pcs.count(control->branch_target) == 0 ||
                    block_pcs.count(bb.fallthrough_pc) == 0;
                break;
            case ee::e_ee_flow::FLOW_CALL:
                // The callee executes outside this translated function.
                exits_to_dispatcher = true;
                break;
            case ee::e_ee_flow::FLOW_JUMP:
                exits_to_dispatcher = exits_to_dispatcher ||
                    control->jump_target == 0 ||
                    block_pcs.count(control->jump_target) == 0;
                break;
            case ee::e_ee_flow::FLOW_RETURN:
            case ee::e_ee_flow::FLOW_EXCEPTION:
                exits_to_dispatcher = true;
                break;
            default:
                break;
            }
        }
        else if (bb.successors.empty() ||
                 (bb.fallthrough_pc != 0 && block_pcs.count(bb.fallthrough_pc) == 0))
        {
            // Straight-line end of the discovered function: the emitted
            // continuation is a host-dispatcher exit.
            exits_to_dispatcher = true;
        }

        if (exits_to_dispatcher)
            dispatch_exit_blocks.insert(bb.start_pc);
    }

    for (const auto& bb : fn.blocks)
    {
        live_in[bb.start_pc] = {};
        live_out[bb.start_pc] = {};
    }

    // Iterate to fixpoint.
    bool changed = true;
    while (changed)
    {
        changed = false;
        for (size_t i = 0; i < fn.blocks.size(); ++i)
        {
            const auto& bb = fn.blocks[i];
            const auto& insns = block_insns_vec[i];

            // live_out[B] = U live_in[succ]
            std::set<uint8_t> new_out;
            for (uint32_t succ : bb.successors)
            {
                auto it = live_in.find(succ);
                if (it != live_in.end())
                    new_out.insert(it->second.begin(), it->second.end());
            }
            if (dispatch_exit_blocks.count(bb.start_pc) != 0)
                new_out.insert(all_arch_gprs.begin(), all_arch_gprs.end());
            if (new_out != live_out[bb.start_pc])
            {
                live_out[bb.start_pc] = new_out;
                changed = true;
            }

            // live_in[B] = (live_out[B] - killed[B]) U read_before_write[B]
            const auto& written = block_killed_map[bb.start_pc];
            const auto& rbw = block_rbw_map[bb.start_pc];
            std::set<uint8_t> new_in;
            for (uint8_t r : live_out[bb.start_pc])
                if (written.count(r) == 0) new_in.insert(r);
            for (uint8_t r : rbw) new_in.insert(r);
            if (loop_headers.count(bb.start_pc) != 0u)
            {
                // A loop-budget exit can occur at this block *before*
                // it executes. Make all GPRs architecturally observable
                // on incoming edges, not merely those used by the loop.
                new_in.insert(all_arch_gprs.begin(), all_arch_gprs.end());
            }
            if (new_in != live_in[bb.start_pc])
            {
                live_in[bb.start_pc] = new_in;
                changed = true;
            }
        }
    }

    begin_function(func_name);

    if (!fn.blocks.empty())
    {
        // Re-enter at the block named by cpu.m_pc when a callee returns to a
        // continuation inside this translated function. Zero remains accepted
        // as a legacy initial-PC sentinel; every other unknown PC must go back
        // to the host dispatcher rather than restarting the function.
        uint32_t entry_block_pc = fn.entry_pc;
        if (block_pcs.count(entry_block_pc) == 0)
            entry_block_pc = fn.blocks[0].start_pc;

        const std::string pc_ptr = state_field(6);
        const std::string guest_pc = newtemp();
        m_out += "  " + guest_pc + " = load i32, ptr " + pc_ptr + "\n";
        m_out += "  switch i32 " + guest_pc + ", label %dispatch_unknown [\n";
        if (fn.entry_pc != 0)
        {
            m_out += "    i32 " + std::to_string(fn.entry_pc) +
                     ", label %" + block_label(entry_block_pc) + "\n";
        }
        m_out += "    i32 0, label %" + block_label(entry_block_pc) + "\n";
        for (const auto& bb : fn.blocks)
        {
            if (bb.start_pc == entry_block_pc || bb.start_pc == 0)
                continue;
            m_out += "    i32 " + std::to_string(bb.start_pc) +
                     ", label %" + block_label(bb.start_pc) + "\n";
        }
        m_out += "  ]\n";
        m_out += "dispatch_unknown:\n";
        const std::string exit_ptr = state_field(7);
        m_out += "  store i32 3, ptr " + exit_ptr + "\n";
        m_out += "  ret i32 3\n";
    }
    else
    {
        m_out += "  br label %" + block_label(0) + "\n";
    }

    std::set<uint32_t> defined_pcs;
    std::set<uint32_t> referenced_pcs;
    for (size_t i = 0; i < fn.blocks.size(); ++i) {
        const auto& bb = fn.blocks[i];
        defined_pcs.insert(bb.start_pc);
        if (bb.fallthrough_pc) referenced_pcs.insert(bb.fallthrough_pc);
        if (bb.target_pc) referenced_pcs.insert(bb.target_pc);
        for (uint32_t s : bb.successors) referenced_pcs.insert(s);
        for (const auto& ins : block_insns_vec[i]) {
            if (ins.branch_target) referenced_pcs.insert(ins.branch_target);
            if (ins.jump_target) referenced_pcs.insert(ins.jump_target);
            if (ins.has_delay_slot) referenced_pcs.insert(ins.pc + 8);
        }
    }
    referenced_pcs.insert(0);

    for (size_t i = 0; i < fn.blocks.size(); ++i) {
        const auto& bb = fn.blocks[i];
        emit_block(block_insns_vec[i], i == fn.blocks.size() - 1, fn.entry_pc,
                   live_in[bb.start_pc], live_out[bb.start_pc],
                   bb.fallthrough_pc, bb.is_terminator,
                   loop_headers.count(bb.start_pc) != 0u, &insn_map);
    }

    // External / unresolved targets return to the host dispatcher. Returning
    // through the zero sentinel loses the guest target PC and makes direct
    // branches/calls into other translated functions look like a normal return.
    for (uint32_t pc : referenced_pcs) {
        if (pc == 0 || defined_pcs.count(pc)) continue;
        m_out += block_label(pc) + ":\n";
        const std::string pc_ptr = state_field(6); // s_ee_cpu_state::m_pc
        m_out += "  store i32 " + std::to_string(pc) + ", ptr " + pc_ptr + "\n";
        const std::string exit_ptr = state_field(7); // m_exit_reason
        m_out += "  store i32 3, ptr " + exit_ptr + "\n";
        m_out += "  ret i32 3\n"; // EE_EXIT_DISPATCH
    }

    m_out += block_label(0);
    m_out += ":\n";
    m_out += "  ret i32 0\n";

    m_out += "\n";
    end_function();

    if (m_out.find("call i32 @ee_vu0_ir_fmac(") != std::string::npos ||
        m_out.find("call i32 @ee_vu0_ir_q(") != std::string::npos ||
        m_out.find("call i32 @ee_vu0_ir_misc(") != std::string::npos)
    {
        append_vu0_macro_ir(m_out, (m_execution_pilots & 2u) != 0u);
        append_selected_vu_fmac_ir(m_out);
        append_selected_vu_fmac4_with_add_ir(m_out);
        m_out += k_vu_q_status_ir;
        m_out += k_vu_fixed_ir;
    }
    if (m_out.find("call i32 @ee_cop1_rsqrt_bits(") != std::string::npos ||
        m_out.find("call i32 @ee_cop1_radix_quotient(") != std::string::npos ||
        m_out.find("call i32 @ee_cop1_radix_root(") != std::string::npos)
    {
        append_selected_cop1_root_ir(m_out);
    }
    if (m_out.find("@ee_cop1_mac_bits(") != std::string::npos)
    {
        append_selected_cop1_mac_ir(m_out);
    }
    if (m_out.find("@ee_cop1_add_bits(") != std::string::npos ||
        m_out.find("@ee_native_add_bits(") != std::string::npos)
    {
        append_selected_cop1_add_ir(m_out);
    }
    if (m_out.find("@ee_cop1_mul_bits(") != std::string::npos)
    {
        append_selected_cop1_mul_ir(m_out);
    }
    m_ctx.ir(optimize_ir(m_out, m_opt_level));
}

} // namespace llvm
