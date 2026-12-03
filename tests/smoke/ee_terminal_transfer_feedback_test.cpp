#include "ee_terminal_transfer_feedback.h"

using ee::c_ee_terminal_transfer_feedback;
using ee::e_ee_feedback_transfer;

constexpr bool test_feedback()
{
    c_ee_terminal_transfer_feedback feedback;
    feedback.reset(false);
    feedback.observe(0x1000u, 0x03e00008u, 0u, 1u); // JR ra
    feedback.observe(0x1004u, 0u, 0u, 2u);
    auto row = feedback.finish(0x2000u, 3u, 1u, 1u);
    if (!row || row->m_source_pc != 0x1000u || row->m_opcode != 0x03e00008u ||
        row->m_source_register != 31u || row->m_destination != 0x2000u ||
        row->m_type != e_ee_feedback_transfer::indirect_jump ||
        feedback.finish(0x2000u, 1u, 0u, 1u) ||
        feedback.finish(0x2000u, 3u, 1u, 2u) ||
        feedback.finish(0x2002u, 3u, 1u, 1u))
    {
        return false;
    }
    feedback.reset(false);
    feedback.observe(0x1000u, 0x0c000800u, 0u, 1u); // JAL 0x2000
    feedback.observe(0x1004u, 0u, 0u, 2u);
    row = feedback.finish(0x2000u, 2u, 0u, 1u);
    if (!row || row->m_type != e_ee_feedback_transfer::direct_call ||
        feedback.finish(0x2004u, 3u, 1u, 1u))
    {
        return false;
    }
    feedback.reset(false);
    feedback.observe(0x1000u, 0x1085fffeu, 0u, 1u); // BEQ a0,a1,-2
    feedback.observe(0x1004u, 0u, 0u, 2u);
    row = feedback.finish(0xffcu, 3u, 1u, 1u);
    if (!row || row->m_source_register != 4u || row->m_second_register != 5u ||
        !feedback.finish(0x1008u, 3u, 1u, 1u) ||
        feedback.finish(0x1010u, 3u, 1u, 1u))
    {
        return false;
    }
    feedback.reset(false);
    feedback.observe(0x1000u, 0x50850003u, 0u, 1u); // BEQL a0,a1,+3
    feedback.observe(0x1004u, 0u, 1u, 1u);
    row = feedback.finish(0x1008u, 3u, 1u, 1u);
    if (!row || !row->m_annulled_slot || feedback.finish(0x1010u, 3u, 1u, 1u))
    {
        return false;
    }
    feedback.reset(false);
    feedback.observe(0x1000u, 0x03e00008u, 0u, 1u);
    feedback.observe(0x1004u, 0x00200008u, 0u, 2u); // branch in delay slot
    feedback.observe(0x1008u, 0u, 0u, 3u);
    if (feedback.finish(0x2000u, 3u, 1u, 1u))
    {
        return false;
    }
    feedback.reset(false);
    feedback.observe(0x1000u, 0x03e00008u, 0u, 1u);
    feedback.observe(0x1004u, 0x0000000cu, 0u, 2u); // syscall in slot
    if (feedback.finish(0x2000u, 2u, 0u, 1u))
    {
        return false;
    }
    feedback.reset(false);
    feedback.observe(0x1000u, 0x03e00008u, 0u, 1u);
    feedback.observe(0x1008u, 0u, 0u, 2u); // missing slot
    if (feedback.finish(0x2000u, 3u, 1u, 1u))
    {
        return false;
    }
    feedback.reset(false);
    feedback.observe(0x1000u, 0x03e00008u, 0u, 1u);
    feedback.observe(0x1004u, 0u, 0u, 3u); // lost observation
    if (feedback.finish(0x2000u, 3u, 1u, 1u))
    {
        return false;
    }
    feedback.reset(true); // entered in a pending delay slot
    feedback.observe(0x1000u, 0x03e00008u, 0u, 1u);
    feedback.observe(0x1004u, 0u, 0u, 2u);
    return !feedback.finish(0x2000u, 3u, 1u, 1u);
}

static_assert(test_feedback());

int main()
{
    return test_feedback() ? 0 : 1;
}
