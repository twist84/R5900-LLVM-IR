#include "ee_isolated_replay_probe.h"

#include <filesystem>
#include <fstream>
#include <string>

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        return 1;
    }
    const auto root = std::filesystem::path(argv[1]);
    ee::c_ee_isolated_replay_probe probe;
    if (!probe.open(argv[1]))
    {
        return 2;
    }
    ee::ee_memory memory(ee::c_ee_isolated_replay_probe::k_ram_size);
    ee::s_ee_cpu_state cpu{};
    ee::s_ee_vu0_state vu0{};
    ee::s_ee_runtime runtime{};
    runtime.m_user = &memory;
    runtime.m_vu0_state = &vu0;
    runtime.m_fastmem_word_base = memory.physical_ram_span(
        0u, ee::c_ee_isolated_replay_probe::k_ram_size);
    runtime.m_fastmem_word_size = ee::c_ee_isolated_replay_probe::k_ram_size;
    if (runtime.m_fastmem_word_base == nullptr)
    {
        return 3;
    }
    uint32_t writes = 0u;
    runtime.m_mmio_user = &writes;
    runtime.m_mmio_write = [](void* user, uint32_t, uint32_t, const ee::s_ee_u128*)
    {
        ++*static_cast<uint32_t*>(user);
        return true;
    };
    cpu.m_pc = 0x00178de8u;
    const auto ordinary = [](ee::s_ee_cpu_state* state, ee::s_ee_runtime* context)
    {
        ++context->m_guest_instruction_attempts;
        ++context->m_reference_instruction_slots;
        ee::ee_observe_timing_event(*context, state->m_pc, 0x24020001u, 0u, 0u,
            context->m_guest_instruction_attempts, context->m_reference_instruction_slots);
        auto* ram = static_cast<ee::ee_memory*>(context->m_user);
        ram->write32(0x1000u, 0x12345678u);
        ram->write8(ee::ee_memory::k_scratchpad_base, 0xa5u);
        context->m_fastmem_word_base[0x2000u] = 0x5au;
        context->m_vu0_state->m_vi[1] = 42u;
        state->m_gpr[2].m_lo = 1u;
        state->m_pc = 0x001bd58cu;
        return 0u;
    };
    if (probe.invoke(cpu, runtime, memory, vu0, true, 0x00178de8u, 1u, ordinary) != 0u ||
        cpu.m_gpr[2].m_lo != 1u || memory.read32(0x1000u) != 0x12345678u ||
        memory.read8(0x2000u) != 0x5au || runtime.m_guest_instruction_attempts != 1u ||
        runtime.m_timing_observer != nullptr || runtime.m_mmio_user != &writes)
    {
        return 4;
    }
    const auto device = [](ee::s_ee_cpu_state* state, ee::s_ee_runtime* context)
    {
        ++context->m_guest_instruction_attempts;
        ++context->m_reference_instruction_slots;
        ee::ee_observe_timing_event(*context, state->m_pc, 0xac420000u, 0u, 0u,
            context->m_guest_instruction_attempts, context->m_reference_instruction_slots);
        const ee::s_ee_u128 value{7u, 0u};
        (void)context->m_mmio_write(context->m_mmio_user, 0x10000000u, 4u, &value);
        state->m_pc = 0x00178de8u;
        return 3u;
    };
    if (probe.invoke(cpu, runtime, memory, vu0, true, 0x001bcee0u, 2u, device) != 3u ||
        writes != 1u || runtime.m_guest_instruction_attempts != 2u || !probe.finish())
    {
        return 5;
    }
    std::ifstream receipt(root / "receipt.csv");
    std::string header, first, second;
    std::getline(receipt, header);
    std::getline(receipt, first);
    std::getline(receipt, second);
    const bool exact = first.ends_with(",1,1,1,1,1,1,1,1,1") &&
        second.ends_with(",0,0,0,0,0,0,0,0,0");
    receipt.close();
    std::error_code error;
    std::filesystem::remove_all(root, error);
    return exact && !error ? 0 : 6;
}
