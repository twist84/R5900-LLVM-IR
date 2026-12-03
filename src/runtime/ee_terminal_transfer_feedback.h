#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace ee
{

// Diagnostic only: reached native instruction events are not cycle timestamps.
// A candidate is evidence of a terminal transfer, not permission to chain.
enum class e_ee_feedback_transfer : uint8_t
{
    direct_jump,
    direct_call,
    indirect_jump,
    indirect_call,
    conditional,
    conditional_link
};

struct s_ee_feedback_transfer
{
    uint32_t m_source_pc = 0u;
    uint32_t m_opcode = 0u;
    uint32_t m_destination = 0u;
    uint8_t m_source_register = 0xffu;
    uint8_t m_second_register = 0xffu;
    e_ee_feedback_transfer m_type = e_ee_feedback_transfer::direct_jump;
    bool m_annulled_slot = false;
};

class c_ee_terminal_transfer_feedback
{
public:
    constexpr void reset(bool pending_delay)
    {
        m_count = 0u;
        m_valid = !pending_delay;
    }

    constexpr void observe(uint32_t pc, uint32_t opcode, uint32_t kind, uint64_t attempt)
    {
        // Do not attribute HLE/interpreter events or discontinuous observations
        // to a native invocation. Kind 1 is an annulled branch-likely slot.
        if (kind > 1u || (pc & 3u) != 0u ||
            (m_count != 0u && (attempt < m_events[2].m_attempt ||
                attempt - m_events[2].m_attempt != (kind == 0u ? 1u : 0u))))
        {
            m_valid = false;
        }
        m_events[0] = m_events[1];
        m_events[1] = m_events[2];
        m_events[2] = {pc, opcode, kind, attempt};
        if (m_count < 3u)
        {
            ++m_count;
        }
    }

    constexpr std::optional<s_ee_feedback_transfer> finish(uint32_t destination,
        uint32_t exit_reason, uint32_t status, uint32_t dispatch_count) const
    {
        // RETURN/EXTERNAL_CALL/DISPATCH only; exception, yield, multi-entry
        // and failed admission paths are not evidence of a terminal branch.
        std::optional<s_ee_feedback_transfer> result;
        if (m_valid && m_count >= 2u && dispatch_count == 1u && status <= 1u &&
            (exit_reason == 0u || exit_reason == 2u || exit_reason == 3u) &&
            (destination & 3u) == 0u)
        {
            const s_event& branch = m_events[1];
            const s_event& slot = m_events[2];
            const s_decoded decoded = decode(branch.m_opcode);
            const bool nested = m_count == 3u && m_events[0].m_kind == 0u &&
                m_events[0].m_pc + 4u == branch.m_pc &&
                control_like(m_events[0].m_opcode);
            if (branch.m_kind == 0u && decoded.m_valid && !nested &&
                branch.m_pc + 4u == slot.m_pc &&
                (slot.m_kind == 1u || !control_like(slot.m_opcode)) &&
                matches_destination(decoded, branch, slot, destination))
            {
                result = s_ee_feedback_transfer{branch.m_pc, branch.m_opcode,
                    destination, decoded.m_rs, decoded.m_rt, decoded.m_type,
                    slot.m_kind == 1u};
            }
        }
        return result;
    }

private:
    struct s_event
    {
        uint32_t m_pc = 0u;
        uint32_t m_opcode = 0u;
        uint32_t m_kind = 0u;
        uint64_t m_attempt = 0u;
    };

    struct s_decoded
    {
        e_ee_feedback_transfer m_type = e_ee_feedback_transfer::direct_jump;
        uint8_t m_rs = 0xffu;
        uint8_t m_rt = 0xffu;
        bool m_likely = false;
        bool m_valid = false;
    };

    static constexpr s_decoded decode(uint32_t word)
    {
        const uint32_t op = word >> 26u;
        const auto rs = static_cast<uint8_t>((word >> 21u) & 31u);
        const auto rt = static_cast<uint8_t>((word >> 16u) & 31u);
        const uint32_t funct = word & 63u;
        s_decoded value;
        if (op == 0u && (funct == 8u || funct == 9u) &&
            rt == 0u && (word & 0x7c0u) == 0u &&
            (funct == 9u || (word & 0xf800u) == 0u))
        {
            value = {funct == 8u ? e_ee_feedback_transfer::indirect_jump :
                e_ee_feedback_transfer::indirect_call, rs, 0xffu, false, true};
        }
        else if (op == 2u || op == 3u)
        {
            value = {op == 2u ? e_ee_feedback_transfer::direct_jump :
                e_ee_feedback_transfer::direct_call, 0xffu, 0xffu, false, true};
        }
        else if (op == 1u && (rt <= 3u || (rt >= 16u && rt <= 19u)))
        {
            value = {rt >= 16u ? e_ee_feedback_transfer::conditional_link :
                e_ee_feedback_transfer::conditional, rs, 0xffu,
                (rt & 2u) != 0u, true};
        }
        else if ((op >= 4u && op <= 7u) || (op >= 20u && op <= 23u))
        {
            const bool two_registers = (op & 3u) <= 1u;
            if (two_registers || rt == 0u)
            {
                value = {e_ee_feedback_transfer::conditional, rs,
                    two_registers ? rt : static_cast<uint8_t>(0xffu), op >= 20u, true};
            }
        }
        else if (op >= 16u && op <= 18u && rs == 8u && rt <= 3u)
        {
            value = {e_ee_feedback_transfer::conditional, 0xffu, 0xffu,
                (rt & 2u) != 0u, true};
        }
        return value;
    }

    static constexpr bool control_like(uint32_t word)
    {
        const uint32_t op = word >> 26u;
        const uint32_t funct = word & 63u;
        // Reject even unrecognized REGIMM/COP branches and trap-like slots.
        return (op >= 1u && op <= 7u) || (op >= 20u && op <= 23u) ||
            (op == 0u && (funct == 8u || funct == 9u || funct == 12u ||
                funct == 13u || (funct >= 48u && funct <= 54u))) ||
            (op >= 16u && op <= 18u && ((word >> 21u) & 31u) == 8u) ||
            word == 0x42000018u || word == 0x4200001fu;
    }

    static constexpr bool matches_destination(const s_decoded& decoded,
        const s_event& branch, const s_event& slot, uint32_t destination)
    {
        bool match = false;
        const uint32_t next = branch.m_pc + 4u;
        if (slot.m_kind == 1u)
        {
            match = decoded.m_likely && destination == next + 4u;
        }
        else if (decoded.m_type == e_ee_feedback_transfer::indirect_jump ||
            decoded.m_type == e_ee_feedback_transfer::indirect_call)
        {
            match = true;
        }
        else if (decoded.m_type == e_ee_feedback_transfer::direct_jump ||
            decoded.m_type == e_ee_feedback_transfer::direct_call)
        {
            match = destination == ((next & 0xf0000000u) |
                ((branch.m_opcode & 0x03ffffffu) << 2u));
        }
        else
        {
            uint32_t displacement = branch.m_opcode & 0xffffu;
            if ((displacement & 0x8000u) != 0u)
            {
                displacement |= 0xffff0000u;
            }
            match = destination == next + (displacement << 2u) ||
                (!decoded.m_likely && destination == next + 4u);
        }
        return match;
    }

    std::array<s_event, 3u> m_events{};
    uint32_t m_count = 0u;
    bool m_valid = false;
};

} // namespace ee
