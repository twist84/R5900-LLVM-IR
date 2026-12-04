#include "ee_isolated_replay_probe.h"
#include "ee_dispatcher.h"

#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace ee
{

// Offline only: no live runner, no admission IRQ, no real MMIO/VU scheduler.
// P22 snapshots are taken inside the already admitted native invocation.
class c_ee_offline_replay
{
    using t_probe = c_ee_isolated_replay_probe;
    using t_resolve = t_ee_translated_entry (*)(uint32_t);
    using t_owner = uint32_t (*)(uint32_t, t_ee_translated_entry);

    template<typename t_data>
    static bool read_file(const std::filesystem::path& path, t_data* data, size_t bytes)
    {
        std::ifstream input(path, std::ios::binary);
        return input.read(reinterpret_cast<char*>(data), static_cast<std::streamsize>(bytes)) &&
            input.peek() == std::char_traits<char>::eof();
    }

    static bool restore_runtime(s_ee_runtime& runtime,
        const t_probe::t_scalar_snapshot& words)
    {
        // This first corpus is compatibility-clock, zero scheduler yields,
        // no fastmem, no perf event authorization, no active idle probe.
        // Reject unsupported states rather than approximate missing state.
        if (words[30] != 2u || words[32] != 0u || words[33] != 0u ||
            words[34] != 0u || words[6] != 0u || words[7] != 0u ||
            words[20] != 0u || words[21] != 0u || words[22] != 0u)
        {
            return false;
        }
        runtime.m_loop_safepoint_limit = static_cast<decltype(runtime.m_loop_safepoint_limit)>(words[0u]);
        runtime.m_loop_safepoint_remaining = static_cast<decltype(runtime.m_loop_safepoint_remaining)>(words[1u]);
        runtime.m_guest_instruction_attempts = static_cast<decltype(runtime.m_guest_instruction_attempts)>(words[2u]);
        runtime.m_loop_safepoint_yield_enabled = static_cast<decltype(runtime.m_loop_safepoint_yield_enabled)>(words[3u]);
        runtime.m_reference_instruction_slots = static_cast<decltype(runtime.m_reference_instruction_slots)>(words[4u]);
        runtime.m_hle_timing_boundaries = static_cast<decltype(runtime.m_hle_timing_boundaries)>(words[5u]);
        runtime.m_timing_observer_failed = static_cast<decltype(runtime.m_timing_observer_failed)>(words[6u]);
        runtime.m_idle_probe_state = static_cast<decltype(runtime.m_idle_probe_state)>(words[7u]);
        runtime.m_idle_probe_hit_pc = static_cast<decltype(runtime.m_idle_probe_hit_pc)>(words[8u]);
        runtime.m_idle_probe_remaining = static_cast<decltype(runtime.m_idle_probe_remaining)>(words[9u]);
        runtime.m_perf_control = static_cast<decltype(runtime.m_perf_control)>(words[10u]);
        runtime.m_cop0_clock_idle = static_cast<decltype(runtime.m_cop0_clock_idle)>(words[11u]);
        runtime.m_cop0_clock_last = static_cast<decltype(runtime.m_cop0_clock_last)>(words[12u]);
        runtime.m_cop0_clock_count = static_cast<decltype(runtime.m_cop0_clock_count)>(words[13u]);
        runtime.m_cop0_clock_compare = static_cast<decltype(runtime.m_cop0_clock_compare)>(words[14u]);
        runtime.m_cop0_clock_ip7 = static_cast<decltype(runtime.m_cop0_clock_ip7)>(words[15u]);
        runtime.m_cop0_clock_initialized = static_cast<decltype(runtime.m_cop0_clock_initialized)>(words[16u]);
        runtime.m_perf_compat_last = static_cast<decltype(runtime.m_perf_compat_last)>(words[17u]);
        runtime.m_perf_compat_fault = static_cast<decltype(runtime.m_perf_compat_fault)>(words[18u]);
        runtime.m_last_exception_in_bd_slot = static_cast<decltype(runtime.m_last_exception_in_bd_slot)>(words[19u]);
        runtime.m_fastmem_word_size = static_cast<decltype(runtime.m_fastmem_word_size)>(words[20u]);
        runtime.m_fastmem_other_scalar_size = static_cast<decltype(runtime.m_fastmem_other_scalar_size)>(words[21u]);
        runtime.m_fastmem_quad_size = static_cast<decltype(runtime.m_fastmem_quad_size)>(words[22u]);
        runtime.m_pcsx2_shadow_eighth_cycles = static_cast<decltype(runtime.m_pcsx2_shadow_eighth_cycles)>(words[23u]);
        runtime.m_pcsx2_shadow_attempts = static_cast<decltype(runtime.m_pcsx2_shadow_attempts)>(words[24u]);
        runtime.m_pcsx2_shadow_failed = static_cast<decltype(runtime.m_pcsx2_shadow_failed)>(words[25u]);
        runtime.m_event_budget_yield_enabled = static_cast<decltype(runtime.m_event_budget_yield_enabled)>(words[26u]);
        runtime.m_event_budget_slot_deadline = static_cast<decltype(runtime.m_event_budget_slot_deadline)>(words[27u]);
        runtime.m_perf_counter[0] = static_cast<decltype(runtime.m_perf_counter[0] + 0u)>(words[28u]);
        runtime.m_perf_counter[1] = static_cast<decltype(runtime.m_perf_counter[1] + 0u)>(words[29u]);
        return runtime.m_ee_cycle_scheduler.install_reference_compatibility_source() &&
            runtime.m_ee_cycle_scheduler.publish_cycle(words[31]) &&
            t_probe::scalars(runtime) == words;
    }

    static bool restore_tlb(ee_memory& memory,
        const std::array<uint32_t, c_ee_tlb::k_entry_count * 5u>& words)
    {
        for (uint32_t i = 0u; i < c_ee_tlb::k_entry_count; ++i)
        {
            const size_t index = static_cast<size_t>(i) * 5u;
            if (words[index] > 1u ||
                (words[index] == 1u && !memory.tlb().write(i, words[index + 1u],
                    words[index + 2u], words[index + 3u], words[index + 4u])))
            {
                return false;
            }
        }
        return t_probe::tlb_words(memory) == words;
    }

    static bool apply_delta(const std::filesystem::path& path,
        std::vector<uint8_t>& ram)
    {
        std::ifstream input(path, std::ios::binary);
        if (!input)
        {
            return false;
        }
        uint32_t previous = 0u;
        bool first = true;
        while (input.peek() != std::char_traits<char>::eof())
        {
            uint32_t page = 0u;
            if (!input.read(reinterpret_cast<char*>(&page), sizeof(page)) ||
                page >= t_probe::k_ram_size / t_probe::k_page_size ||
                (!first && page <= previous))
            {
                return false;
            }
            const size_t offset = static_cast<size_t>(page) * t_probe::k_page_size;
            std::array<uint8_t, t_probe::k_page_size> bytes{};
            if (!input.read(reinterpret_cast<char*>(bytes.data()), bytes.size()) ||
                std::memcmp(ram.data() + offset, bytes.data(), bytes.size()) == 0)
            {
                return false;
            }
            std::memcpy(ram.data() + offset, bytes.data(), bytes.size());
            first = false;
            previous = page;
        }
        return !input.bad();
    }

    static bool trace_equal(const std::filesystem::path& path,
        const t_probe::s_observer& observed)
    {
        std::ifstream input(path);
        std::string expected;
        if (!std::getline(input, expected) ||
            expected != "attempt,slot,pc,opcode,kind,service")
        {
            return false;
        }
        for (uint32_t i = 0u; i < observed.m_count; ++i)
        {
            const auto& event = observed.m_events[i];
            std::ostringstream actual;
            actual << event.m_attempt << ',' << event.m_slot << ',' << event.m_pc <<
                ',' << event.m_opcode << ',' << event.m_kind << ',' << event.m_service;
            if (!std::getline(input, expected) || expected != actual.str())
            {
                return false;
            }
        }
        return !observed.m_overflow && !std::getline(input, expected) && input.eof();
    }

    static bool stub_read(void*, uint32_t, uint32_t, s_ee_u128*)
    {
        return false;
    }
    static bool stub_write(void*, uint32_t, uint32_t, const s_ee_u128*)
    {
        return false;
    }
    static uint32_t stub_vu(void*, s_ee_cpu_state*, s_ee_vu0_state*, uint32_t, uint32_t)
    {
        return 1u;
    }
    static uint32_t stub_control(void*, s_ee_cpu_state*, s_ee_vu0_state*,
        uint32_t, uint32_t, uint32_t)
    {
        return 1u;
    }

public:
    static bool run(const std::filesystem::path& folder, t_resolve resolve,
        t_owner identify, uint32_t entry_pc, uint32_t owner_pc, uint32_t expected_reason,
        uint32_t repetitions)
    {
        s_ee_cpu_state cpu{}, expected_cpu{};
        s_ee_vu0_state vu0{}, expected_vu0{};
        t_probe::t_scalar_snapshot before{}, after{};
        std::array<uint32_t, c_ee_tlb::k_entry_count * 5u> tlb_before{}, tlb_after{};
        std::array<uint8_t, ee_memory::k_scratchpad_size> scratch{}, expected_scratch{};
        ee_memory memory(t_probe::k_ram_size);
        memory.set_kseg_ram_aliases(true);
        auto* ram = memory.physical_ram_span(0u, t_probe::k_ram_size);
        if (ram == nullptr ||
            !read_file(folder / "ram-before.bin", ram, t_probe::k_ram_size) ||
            !read_file(folder / "cpu-before.bin", &cpu, sizeof(cpu)) ||
            !read_file(folder / "cpu-after.bin", &expected_cpu, sizeof(expected_cpu)) ||
            !read_file(folder / "vu0-before.bin", &vu0, sizeof(vu0)) ||
            !read_file(folder / "vu0-after.bin", &expected_vu0, sizeof(expected_vu0)) ||
            !read_file(folder / "runtime-before.bin", before.data(), sizeof(before)) ||
            !read_file(folder / "runtime-after.bin", after.data(), sizeof(after)) ||
            !read_file(folder / "tlb-before.bin", tlb_before.data(), sizeof(tlb_before)) ||
            !read_file(folder / "tlb-after.bin", tlb_after.data(), sizeof(tlb_after)) ||
            !read_file(folder / "scratch-before.bin", scratch.data(), scratch.size()) ||
            !read_file(folder / "scratch-after.bin", expected_scratch.data(), expected_scratch.size()) ||
            cpu.m_pc != entry_pc || !restore_tlb(memory, tlb_before))
        {
            return false;
        }
        for (uint32_t i = 0u; i < scratch.size(); ++i)
        {
            memory.write8(ee_memory::k_scratchpad_base + i, scratch[i]);
        }
        std::vector<uint8_t> expected_ram(ram, ram + t_probe::k_ram_size);
        if (!apply_delta(folder / "ram-after-delta.bin", expected_ram))
        {
            return false;
        }
        s_ee_runtime runtime{};
        if (!restore_runtime(runtime, before))
        {
            return false;
        }
        runtime.m_user = &memory;
        runtime.m_vu0_state = &vu0;
        runtime.m_mmio_read = stub_read;
        runtime.m_mmio_write = stub_write;
        runtime.m_vu0_sync = stub_vu;
        runtime.m_vu0_start = stub_vu;
        runtime.m_vu0_control = stub_control;
        const auto entry = resolve(entry_pc);
        if (entry == nullptr || identify(entry_pc, entry) != owner_pc)
        {
            return false;
        }
        // Preserve the admitted input before the traced correctness run.
        // Benchmark mode is diagnostic only: restore and check the entire
        // architectural state outside every measured native interval.
        s_ee_cpu_state initial_cpu{};
        s_ee_vu0_state initial_vu0{};
        std::memcpy(&initial_cpu, &cpu, sizeof(cpu));
        std::memcpy(&initial_vu0, &vu0, sizeof(vu0));
        const auto initial_runtime = runtime;
        const auto initial_tlb = memory.tlb();
        std::vector<uint8_t> initial_ram;
        if (repetitions != 0u)
        {
            initial_ram.assign(ram, ram + t_probe::k_ram_size);
        }
        t_probe::s_observer observed{t_probe::k_late_trace_capacity};
        t_probe::s_callbacks callbacks(runtime, observed, false);
        callbacks.install(runtime);
        const uint32_t reason = entry(&cpu, &runtime);
        callbacks.restore(runtime);
        const bool cpu_equal = std::memcmp(&cpu, &expected_cpu, sizeof(cpu)) == 0;
        const bool vu0_equal = std::memcmp(&vu0, &expected_vu0, sizeof(vu0)) == 0;
        const bool ram_equal = std::memcmp(ram, expected_ram.data(), expected_ram.size()) == 0;
        const auto* actual_scratch = memory.read_span(ee_memory::k_scratchpad_base,
            ee_memory::k_scratchpad_size);
        const bool scratch_equal = actual_scratch != nullptr &&
            std::memcmp(actual_scratch, expected_scratch.data(), expected_scratch.size()) == 0;
        const bool tlb_equal = t_probe::tlb_words(memory) == tlb_after;
        const bool runtime_equal = t_probe::scalars(runtime) == after;
        const bool events_equal = observed.complete(before[2], after[2]) &&
            trace_equal(folder / "trace.csv", observed);
        const bool exit_equal = reason == expected_reason && cpu.m_pc == expected_cpu.m_pc;
        const bool exact = cpu_equal && vu0_equal && ram_equal && scratch_equal &&
            tlb_equal && runtime_equal && events_equal && exit_equal && observed.m_callbacks == 0u;
        std::cout << "entry,owner,events,callbacks,cpu,vu0,ram,scratch,tlb,runtime,trace,exit,exact\n"
            << entry_pc << ',' << owner_pc << ',' << observed.m_count << ',' <<
            observed.m_callbacks << ',' << cpu_equal << ',' << vu0_equal << ',' <<
            ram_equal << ',' << scratch_equal << ',' << tlb_equal << ',' << runtime_equal <<
            ',' << events_equal << ',' << exit_equal << ',' << exact << '\n';
        if (!exact || repetitions == 0u)
        {
            return exact;
        }

        using t_clock = std::chrono::steady_clock;
        static constexpr uint32_t k_warmup = 8u;
        std::cout << "iteration,resolve_invoke_ns,empty_clock_ns\n";
        for (uint32_t i = 0u; i < repetitions + k_warmup; ++i)
        {
            std::memcpy(&cpu, &initial_cpu, sizeof(cpu));
            std::memcpy(&vu0, &initial_vu0, sizeof(vu0));
            runtime = initial_runtime;
            memory.tlb() = initial_tlb;
            std::memcpy(ram, initial_ram.data(), initial_ram.size());
            for (uint32_t offset = 0u; offset < scratch.size(); ++offset)
            {
                memory.write8(ee_memory::k_scratchpad_base + offset, scratch[offset]);
            }
            t_probe::s_observer guard{t_probe::k_late_trace_capacity};
            t_probe::s_callbacks guarded(runtime, guard, false);
            guarded.install(runtime);
            // The traced invocation above already checked event equality.
            // No instruction-observer overhead in the measured invocation.
            runtime.m_timing_observer = nullptr;
            const auto empty_start = t_clock::now();
            const auto empty_end = t_clock::now();
            const auto start = t_clock::now();
            const auto resolved = resolve(entry_pc);
            const uint32_t actual_reason = resolved != nullptr ?
                resolved(&cpu, &runtime) : 0xffffffffu;
            const auto end = t_clock::now();
            guarded.restore(runtime);

            const auto* post_scratch = memory.read_span(
                ee_memory::k_scratchpad_base, ee_memory::k_scratchpad_size);
            const bool repeat_exact = resolved == entry &&
                actual_reason == expected_reason && guard.m_callbacks == 0u &&
                std::memcmp(&cpu, &expected_cpu, sizeof(cpu)) == 0 &&
                std::memcmp(&vu0, &expected_vu0, sizeof(vu0)) == 0 &&
                std::memcmp(ram, expected_ram.data(), expected_ram.size()) == 0 &&
                post_scratch != nullptr &&
                std::memcmp(post_scratch, expected_scratch.data(), expected_scratch.size()) == 0 &&
                t_probe::tlb_words(memory) == tlb_after &&
                t_probe::scalars(runtime) == after;
            if (!repeat_exact)
            {
                std::cerr << "untraced repeat differed at iteration " << i << '\n';
                return false;
            }
            if (i >= k_warmup)
            {
                const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    end - start).count();
                const auto empty = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    empty_end - empty_start).count();
                std::cout << i - k_warmup << ',' << elapsed << ',' << empty << '\n';
            }
        }
        return true;
    }

    static int main(int argc, char** argv)
    {
        if (argc != 6 && argc != 7)
        {
            std::cerr << "usage: ee_offline_replay library case entry-decimal owner-decimal reason [repetitions]\n";
            return 2;
        }
        std::array<uint32_t, 4u> args{};
        for (size_t i = 0u; i < static_cast<size_t>(argc - 3); ++i)
        {
            const std::string_view s(argv[i + 3u]);
            const auto result = std::from_chars(s.data(), s.data() + s.size(), args[i]);
            if (result.ec != std::errc{} || result.ptr != s.data() + s.size())
            {
                return 2;
            }
        }
        if (args[3] > 4096u || (argc == 7 && args[3] == 0u))
        {
            return 2;
        }
#if defined(_WIN32)
        const auto module = LoadLibraryW(std::filesystem::path(argv[1]).wstring().c_str());
        if (module == nullptr)
        {
            return 2;
        }
        const auto resolve = reinterpret_cast<t_resolve>(GetProcAddress(module, "ee_game_resolve_entry"));
        const auto owner = reinterpret_cast<t_owner>(GetProcAddress(module, "ee_game_resolve_owner"));
#else
        void* module = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
        if (module == nullptr)
        {
            return 2;
        }
        const auto resolve = reinterpret_cast<t_resolve>(dlsym(module, "ee_game_resolve_entry"));
        const auto owner = reinterpret_cast<t_owner>(dlsym(module, "ee_game_resolve_owner"));
#endif
        const bool ok = resolve != nullptr && owner != nullptr &&
            run(argv[2], resolve, owner, args[0], args[1], args[2], args[3]);
#if defined(_WIN32)
        FreeLibrary(module);
#else
        dlclose(module);
#endif
        return ok ? 0 : 1;
    }
};

} // namespace ee

int main(int argc, char** argv)
{
    return ee::c_ee_offline_replay::main(argc, argv);
}
