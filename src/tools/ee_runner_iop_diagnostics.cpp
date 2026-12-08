#include "ee_runner_iop_diagnostics.h"
#include "iop_kernel.h"

#include <algorithm>
#include <cstdio>
#include <limits>

namespace ee::runner_detail
{
// Inspect guest IOP contexts only at bounded EE WaitSema checkpoints.
// A loaded IRX's module/thread "started" bit does not prove the
// scheduler ever entered its code or reached sceSifRegisterRpc.
void dump_iop_rpc_wait_threads(
    const iop::c_kernel& kernel, uint32_t semaphore_id, uint32_t turn
)
{
    std::fprintf(stderr,
        "IOP RPC wait snapshot: sema=%u turn=%u cycles=%llu "
        "threads=%zu modules=%zu\n",
        semaphore_id, turn,
        static_cast<unsigned long long>(kernel.cycles()),
        kernel.threads().size(), kernel.modules().size());

    for (const auto& item : kernel.threads())
    {
        const iop::s_kernel_thread& thread = item.second;
        const uint32_t pc = thread.m_cpu.m_pc;
        const uint32_t region = pc & 0xe0000000u;
        const uint32_t physical = pc & 0x1fffffffu;
        const bool ram_pc =
            (region == 0u || region == 0x80000000u ||
             region == 0xa0000000u) &&
            (pc & 3u) == 0u &&
            physical < iop::c_cpu::k_ram_mirror_size;
        const uint32_t backing =
            physical & (iop::c_cpu::k_ram_size - 1u);
        uint32_t module_id = 0u;
        if (ram_pc)
        {
            for (const auto& module : kernel.modules())
            {
                const iop::s_irx_module& irx = module.second.m_irx;
                if (backing >= irx.m_base &&
                    backing - irx.m_base < irx.m_size)
                {
                    module_id = module.first;
                    break;
                }
            }
        }
        uint32_t opcode = 0u;
        const bool fetched = ram_pc && kernel.cpu().read32(pc, &opcode);
        std::fprintf(stderr,
            "IOP RPC wait thread: id=%u status=%u priority=%u "
            "wait=%u wake=%llu entry=0x%08x "
            "pc=0x%08x next=0x%08x backing=0x%08x "
            "opcode=0x%08x fetch=%u image_module=%u "
            "ra=0x%08x gp=0x%08x sp=0x%08x\n",
            item.first, static_cast<uint32_t>(thread.m_status),
            thread.m_priority, thread.m_wait_type,
            static_cast<unsigned long long>(thread.m_wake_cycle),
            thread.m_entry, pc, thread.m_cpu.m_next_pc, backing,
            opcode, fetched ? 1u : 0u, module_id,
            thread.m_cpu.m_gpr[31], thread.m_cpu.m_gpr[28],
            thread.m_cpu.m_gpr[29]);
    }
} 

// Side-effect-free, bounded checkpoint for an outstanding original IOP
// RPC. It distinguishes an actively spinning guest PC from a blocked
// semaphore worker without guessing a result or waking any thread.
void dump_pending_iop_guest_rpc(
    const iop::c_kernel& kernel, uint64_t ee_dispatches,
    size_t pending_calls, const char* phase
)
{
    uint32_t ready = 0u;
    uint32_t blocked = 0u;
    uint32_t faulted = 0u;
    uint32_t highest_ready_priority =
        std::numeric_limits<uint32_t>::max();
    for (const auto& entry : kernel.threads())
    {
        switch (entry.second.m_status)
        {
        case iop::e_thread_status::ready:
        case iop::e_thread_status::running:
            ++ready;
            highest_ready_priority = std::min(
                highest_ready_priority, entry.second.m_priority);
            break;
        case iop::e_thread_status::blocked:
            ++blocked;
            break;
        case iop::e_thread_status::faulted:
            ++faulted;
            break;
        default:
            break;
        }
    }

    std::fprintf(stderr,
        "IOP guest RPC pending snapshot: phase=%s ee_dispatch=%llu "
        "iop_cycles=%llu pending_calls=%zu guest_work=%u "
        "ready=%u blocked=%u faulted=%u threads=%zu "
        "sio2_ctrl_starts=%u sio2_packets=%u sio2_completed=%u\n",
        phase, static_cast<unsigned long long>(ee_dispatches),
        static_cast<unsigned long long>(kernel.cycles()),
        pending_calls, kernel.has_guest_work() ? 1u : 0u,
        ready, blocked, faulted, kernel.threads().size(),
        kernel.hardware().sio2_ctrl_starts(),
        kernel.hardware().sio2_packets(),
        kernel.hardware().sio2_completed_transfers());

    uint32_t sampled_opcode_windows = 0u;
    for (const auto& entry : kernel.threads())
    {
        const iop::s_kernel_thread& thread = entry.second;
        if (thread.m_status == iop::e_thread_status::dormant)
        {
            continue;
        }
        const uint32_t pc = thread.m_cpu.m_pc;
        uint32_t opcode = 0u;
        const bool fetched = kernel.cpu().read32(pc, &opcode);
        std::fprintf(stderr,
            "IOP guest RPC pending context: thread=%u status=%u "
            "priority=%u wait=%u wake=%llu suspended=%u "
            "entry=0x%08x pc=0x%08x next=0x%08x "
            "opcode=0x%08x fetch=%u ra=0x%08x gp=0x%08x "
            "sp=0x%08x v0=0x%08x a0=0x%08x a1=0x%08x "
            "guest_insns=%llu slices=%llu syscalls=%llu "
            "self_restarts=%llu restart_ra=0x%08x "
            "restart_arg=0x%08x last_syscall=0x%08x "
            "last_syscall_pc=0x%08x last_syscall_ra=0x%08x "
            "last_syscall_a0=0x%08x\n",
            entry.first, static_cast<uint32_t>(thread.m_status),
            thread.m_priority, thread.m_wait_type,
            static_cast<unsigned long long>(thread.m_wake_cycle),
            thread.m_interrupts_suspended ? 1u : 0u,
            thread.m_entry, pc, thread.m_cpu.m_next_pc,
            opcode, fetched ? 1u : 0u, thread.m_cpu.m_gpr[31],
            thread.m_cpu.m_gpr[28], thread.m_cpu.m_gpr[29],
            thread.m_cpu.m_gpr[2], thread.m_cpu.m_gpr[4],
            thread.m_cpu.m_gpr[5],
            static_cast<unsigned long long>(thread.m_guest_instructions),
            static_cast<unsigned long long>(thread.m_guest_slices),
            static_cast<unsigned long long>(thread.m_handled_syscalls),
            static_cast<unsigned long long>(thread.m_self_restarts),
            thread.m_last_self_restart_ra, thread.m_last_self_restart_arg,
            thread.m_last_syscall_number, thread.m_last_syscall_pc,
            thread.m_last_syscall_ra, thread.m_last_syscall_a0);

        // At most two highest-priority runnable guest PCs.
        // Previously iterating IDs captured lower-priority ARKD
        // workers instead of the higher-priority PADMAN threads
        // responsible for consuming the budget. The full context
        // lines above still include every non-dormant thread.
        // Do not synthesize any instruction, byte, return or wakeup.
        if (phase[0] == 'f' &&
            (thread.m_status == iop::e_thread_status::ready ||
             thread.m_status == iop::e_thread_status::running) &&
            thread.m_priority == highest_ready_priority &&
            sampled_opcode_windows < 2u &&
            pc >= 0x100u &&
            pc < iop::c_cpu::k_ram_size - 0x180u)
        {
            ++sampled_opcode_windows;
            for (uint32_t group = 0u; group < 8u; ++group)
            {
                const uint32_t first = group * 4u;
                std::fprintf(stderr,
                    "IOP guest RPC pending registers: thread=%u "
                    "r%02u=0x%08x r%02u=0x%08x "
                    "r%02u=0x%08x r%02u=0x%08x\n",
                    entry.first,
                    first, thread.m_cpu.m_gpr[first],
                    first + 1u, thread.m_cpu.m_gpr[first + 1u],
                    first + 2u, thread.m_cpu.m_gpr[first + 2u],
                    first + 3u, thread.m_cpu.m_gpr[first + 3u]);
            }
            const uint32_t fp = thread.m_cpu.m_gpr[30];
            if ((fp & 3u) == 0u &&
                fp != 0u &&
                fp < iop::c_cpu::k_ram_size - 0x20u)
            {
                for (uint32_t offset = 0x10u;
                     offset <= 0x1cu; offset += 4u)
                {
                    uint32_t value = 0u;
                    if (!kernel.cpu().read32(fp + offset, &value))
                    {
                        break;
                    }
                    std::fprintf(stderr,
                        "IOP guest RPC pending stack: thread=%u "
                        "fp=0x%08x offset=0x%02x word=0x%08x\n",
                        entry.first, fp, offset, value);
                }
            }
            // The 09:11 retail opcode window ended before the ARKD
            // inner-loop exit branch. Preserve +/-256 bytes around
            // each sampled PC to include both the body and its bounds.
            const uint32_t start = (pc - 0x100u) & ~3u;
            for (uint32_t index = 0u; index < 129u; ++index)
            {
                const uint32_t address = start + index * 4u;
                uint32_t word = 0u;
                if (!kernel.cpu().read32(address, &word))
                {
                    break;
                }
                std::fprintf(stderr,
                    "IOP guest RPC pending opcode: thread=%u "
                    "address=0x%08x word=0x%08x\n",
                    entry.first, address, word);
            }
        }
    }
}

} // namespace ee::runner_detail
