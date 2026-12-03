#include "ee_terminal_transfer_feedback.h"
#include "ee_transfer_capture.h"
#include <cstring>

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

bool test_capture()
{
    ee::c_ee_transfer_capture capture;
    // Duplicate transfer observations must aggregate, not consume rows.
    for (uint64_t attempt = 10u; attempt < 14u; attempt += 2u)
    {
        capture.begin((attempt - 10u) / 2u + 1u, attempt);
        capture.observe(&capture, 0x1000u, 0x03e00008u, 0u, 0u, attempt + 1u, 0u);
        capture.observe(&capture, 0x1004u, 0u, 0u, 0u, attempt + 2u, 0u);
        capture.finish(0x1000u, 1u, 0x1000u, 0x2000u, 0x2000u,
            3u, 1u, 1u, attempt + 2u, 2u, 0x2000u);
    }
    // Missing first observation must not produce a trusted row.
    capture.begin(3u, 20u);
    capture.observe(&capture, 0x1000u, 0x03e00008u, 0u, 0u, 22u, 0u);
    capture.observe(&capture, 0x1004u, 0u, 0u, 0u, 23u, 0u);
    capture.finish(0x1000u, 1u, 0x1000u, 0x2000u, 0x2000u,
        3u, 1u, 1u, 23u, 2u, 0x2000u);
    // A regular fall-through is counted separately from an observation gap.
    capture.begin(4u, 30u);
    capture.observe(&capture, 0x1000u, 0u, 0u, 0u, 31u, 0u);
    capture.finish(0x1000u, 1u, 0x1000u, 0x1004u, 0x1004u,
        3u, 1u, 1u, 31u, 0u, 0u);
    // A changed final PC must not be attributed to the preceding branch.
    capture.begin(5u, 40u);
    capture.observe(&capture, 0x1000u, 0x03e00008u, 0u, 0u, 41u, 0u);
    capture.observe(&capture, 0x1004u, 0u, 0u, 0u, 42u, 0u);
    capture.finish(0x1000u, 1u, 0x1000u, 0x3000u, 0x2000u,
        3u, 1u, 1u, 42u, 2u, 0x2000u);
    FILE* output = std::tmpfile();
    if (output == nullptr)
    {
        return false;
    }
    bool ok = capture.write(output, 1u, 5u, 1u);
    std::rewind(output);
    char line[512]{};
    ok = ok && std::fgets(line, sizeof(line), output) != nullptr &&
        std::strcmp(line, "ee_transfer_feedback_v1,1,5,1,1,5,5,2,1,2,0,0,1,1,1\n") == 0;
    ok = ok && std::fgets(line, sizeof(line), output) != nullptr;
    ok = ok && std::fgets(line, sizeof(line), output) != nullptr &&
        std::strcmp(line, "00001000,1,00001000,00001000,03e00008,00002000,2,00002000,2,31,255,0,3,1,2\n") == 0;
    ok = ok && std::fgets(line, sizeof(line), output) == nullptr;
    return std::fclose(output) == 0 && ok;
}

int main()
{
    return test_feedback() && test_capture() ? 0 : 1;
}
