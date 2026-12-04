#pragma once

#include "ee_memory.h"
#include "ee_runtime.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <type_traits>
#include <vector>

namespace ee
{

// Diagnostic native self-replay. Captures only the admitted invocation,
// never executes a second invocation against the live guest or device bus.
// No runtime ABI fields are added. Host pointers are not serialized.
class c_ee_isolated_replay_probe
{
public:
    static constexpr uint32_t k_ram_size = 32u * 1024u * 1024u;
    static constexpr uint32_t k_page_size = 4096u;
    static constexpr size_t k_trace_capacity = 4096u;
    static constexpr size_t k_late_trace_capacity = 32768u;
    static constexpr uint64_t k_late_first = 35000000u;
    static constexpr uint64_t k_late_last = 39500000u;

    struct s_target
    {
        uint32_t m_entry;
        uint32_t m_owner;
        bool m_attempted = false;
    };

    bool open(const char* path, bool late = false, bool event_yield = false)
    {
        if (event_yield && !late)
        {
            return false;
        }
        m_late = late;
        m_event_yield = event_yield;
        if (m_late)
        {
            m_targets = {{
                {0x00110304u, 0x001102b0u},
                {0x001102b0u, 0x001102b0u},
                {0x00110568u, 0x001102b0u},
                {0x001106a0u, 0x001106a0u},
                {0x001106f4u, 0x001106a0u},
                {0x00185830u, 0x00185830u},
                {0x00185cb0u, 0x00185cb0u},
                {0x0010aff8u, 0x0010a940u}
            }};
        }
        std::error_code error;
        m_directory = std::filesystem::path(path);
        return std::filesystem::create_directory(m_directory, error) && !error;
    }

    bool wants(uint32_t entry, uint32_t owner, uint64_t dispatch = 0u) const
    {
        if (m_late && (dispatch < k_late_first || dispatch > k_late_last))
        {
            return false;
        }
        for (const auto& target : m_targets)
        {
            if (!target.m_attempted && target.m_entry == entry && target.m_owner == owner)
            {
                return true;
            }
        }
        return false;
    }

    template<typename t_entry>
    uint32_t invoke(s_ee_cpu_state& cpu, s_ee_runtime& runtime,
        ee_memory& memory, s_ee_vu0_state& vu0, bool kseg_ram,
        uint32_t owner, uint64_t dispatch, t_entry entry)
    {
        if (m_late && (dispatch < k_late_first || dispatch > k_late_last))
        {
            return entry(&cpu, &runtime);
        }
        s_target* target = nullptr;
        for (auto& candidate : m_targets)
        {
            if (!candidate.m_attempted && candidate.m_entry == cpu.m_pc &&
                candidate.m_owner == owner)
            {
                target = &candidate;
                break;
            }
        }
        if (target == nullptr)
        {
            return entry(&cpu, &runtime);
        }

        target->m_attempted = true;
        s_result result{};
        result.m_entry = target->m_entry;
        result.m_owner = owner;
        result.m_dispatch = dispatch;

        // Do not replace or share existing trace sinks or host callback
        // state. A capture that cannot be isolated is explicitly rejected.
        const auto* ram = memory.read_span(0u, k_ram_size);
        const auto* scratch = memory.read_span(ee_memory::k_scratchpad_base,
            ee_memory::k_scratchpad_size);
        if (ram == nullptr || scratch == nullptr || runtime.m_user != &memory ||
            runtime.m_vu0_state != &vu0 || runtime.m_instruction_trace != nullptr ||
            runtime.m_guest_store_trace_recent != nullptr ||
            runtime.m_guest_store_trace_enabled || runtime.m_guest_store_trace_remaining != 0u ||
            runtime.m_guest_v0_trace_remaining != 0u || runtime.m_timing_observer != nullptr ||
            runtime.m_timing_observer_failed != 0u || runtime.m_idle_probe_state != 0u ||
            !fastmem_valid(runtime.m_fastmem_word_base, runtime.m_fastmem_word_size, ram) ||
            !fastmem_valid(runtime.m_fastmem_other_scalar_base, runtime.m_fastmem_other_scalar_size, ram) ||
            !fastmem_valid(runtime.m_fastmem_quad_base, runtime.m_fastmem_quad_size, ram))
        {
            result.m_reason = entry(&cpu, &runtime);
            m_results.push_back(result);
            return result.m_reason;
        }
        for (const auto pc : runtime.m_idle_probe_pcs)
        {
            if (pc != 0u)
            {
                result.m_reason = entry(&cpu, &runtime);
                m_results.push_back(result);
                return result.m_reason;
            }
        }

        ee_memory isolated(k_ram_size);
        auto* isolated_ram = isolated.physical_ram_span(0u, k_ram_size);
        if (isolated_ram == nullptr)
        {
            result.m_reason = entry(&cpu, &runtime);
            m_results.push_back(result);
            return result.m_reason;
        }
        isolated.set_kseg_ram_aliases(kseg_ram);
        std::memcpy(isolated_ram, ram, k_ram_size);
        for (uint32_t i = 0u; i < ee_memory::k_scratchpad_size; ++i)
        {
            isolated.write8(ee_memory::k_scratchpad_base + i, scratch[i]);
        }
        isolated.tlb() = memory.tlb();

        s_ee_cpu_state isolated_cpu{};
        s_ee_vu0_state isolated_vu0{};
        static_assert(std::is_trivially_copyable_v<s_ee_cpu_state>);
        static_assert(std::is_trivially_copyable_v<s_ee_vu0_state>);
        std::memcpy(&isolated_cpu, &cpu, sizeof(cpu));
        std::memcpy(&isolated_vu0, &vu0, sizeof(vu0));

        s_ee_runtime isolated_runtime{};
        copy_scalars(isolated_runtime, runtime);
        isolated_runtime.m_user = &isolated;
        isolated_runtime.m_vu0_state = &isolated_vu0;
        isolated_runtime.m_fastmem_word_base =
            runtime.m_fastmem_word_base != nullptr ? isolated_ram : nullptr;
        isolated_runtime.m_fastmem_other_scalar_base =
            runtime.m_fastmem_other_scalar_base != nullptr ? isolated_ram : nullptr;
        isolated_runtime.m_fastmem_quad_base =
            runtime.m_fastmem_quad_base != nullptr ? isolated_ram : nullptr;
        const auto before = scalars(runtime);
        result.m_setup = true;

        // Forward the real callbacks exactly once. They are never forwarded
        // by the isolated copy. Any such callback makes the first replay
        // subset ineligible: the device state itself is not cloned.
        s_observer actual{m_late ? k_late_trace_capacity : k_trace_capacity};
        s_callbacks live(runtime, actual, true);
        live.install(runtime);
        result.m_reason = entry(&cpu, &runtime);
        live.restore(runtime);
        result.m_pc = cpu.m_pc;
        result.m_callbacks = actual.m_callbacks;
        result.m_events = actual.m_count;
        result.m_callback_log_saved = save_callbacks(result, actual);
        result.m_trace_complete = actual.complete(
            isolated_runtime.m_guest_instruction_attempts,
            runtime.m_guest_instruction_attempts);
        const auto after = scalars(runtime);
        // EVENT_YIELD is a committed return from the native entry, before
        // the outer runner services devices. Replay only this invocation.
        // Never emulate device service or a subsequent scheduler resume.
        const auto event_reason = static_cast<uint32_t>(
            e_ee_exit_reason::EE_EXIT_EVENT_YIELD);
        const bool event_eligible = m_event_yield &&
            result.m_reason == event_reason && cpu.m_exit_reason == event_reason &&
            (cpu.m_pc & 3u) == 0u && valid_event_boundary(before, after);
        if (result.m_trace_complete && actual.m_callbacks == 0u &&
            runtime.m_timing_observer_failed == 0u &&
            (result.m_reason == 0u || result.m_reason == 2u ||
                result.m_reason == 3u || event_eligible))
        {
            result.m_eligible = true;
            result.m_saved = save_case(result, before, after, actual,
                isolated_cpu, cpu, isolated_vu0, vu0, isolated, memory);
            s_observer replay{m_late ? k_late_trace_capacity : k_trace_capacity};
            s_callbacks guarded(runtime, replay, false);
            guarded.install(isolated_runtime);
            const uint32_t replay_reason = entry(&isolated_cpu, &isolated_runtime);
            guarded.restore(isolated_runtime);

            result.m_cpu_equal = std::memcmp(&isolated_cpu, &cpu, sizeof(cpu)) == 0;
            result.m_vu0_equal = std::memcmp(&isolated_vu0, &vu0, sizeof(vu0)) == 0;
            result.m_ram_equal = std::memcmp(isolated_ram, ram, k_ram_size) == 0;
            result.m_scratch_equal = std::memcmp(
                isolated.read_span(ee_memory::k_scratchpad_base, ee_memory::k_scratchpad_size),
                scratch, ee_memory::k_scratchpad_size) == 0;
            result.m_tlb_equal = tlb_words(isolated) == tlb_words(memory);
            result.m_runtime_equal = scalars(isolated_runtime) == after;
            result.m_trace_equal = replay.equals(actual);
            result.m_exit_equal = replay_reason == result.m_reason &&
                isolated_cpu.m_pc == cpu.m_pc;
            result.m_replay_callbacks = replay.m_callbacks;
            result.m_exact = result.m_cpu_equal && result.m_vu0_equal &&
                result.m_ram_equal && result.m_scratch_equal && result.m_tlb_equal &&
                result.m_runtime_equal && result.m_trace_equal && result.m_exit_equal &&
                result.m_replay_callbacks == 0u;
        }
        m_results.push_back(result);
        return result.m_reason;
    }

    bool finish() const
    {
        std::ofstream out(m_directory / "receipt.csv", std::ios::binary);
        out << "entry,owner,dispatch,setup,events,callbacks,callback_log_saved,trace_complete,eligible,saved,"
               "reason,pc,replay_callbacks,cpu,vu0,ram,scratch,tlb,runtime,trace,exit,exact\n";
        bool ok = true;
        for (const auto& r : m_results)
        {
            out << r.m_entry << ',' << r.m_owner << ',' << r.m_dispatch << ','
                << r.m_setup << ',' << r.m_events << ',' << r.m_callbacks << ','
                << r.m_callback_log_saved << ',' << r.m_trace_complete << ','
                << r.m_eligible << ',' << r.m_saved << ','
                << r.m_reason << ',' << r.m_pc << ',' << r.m_replay_callbacks << ','
                << r.m_cpu_equal << ',' << r.m_vu0_equal << ',' << r.m_ram_equal << ','
                << r.m_scratch_equal << ',' << r.m_tlb_equal << ',' << r.m_runtime_equal << ','
                << r.m_trace_equal << ',' << r.m_exit_equal << ',' << r.m_exact << '\n';
            ok = ok && (!r.m_setup || r.m_callback_log_saved) &&
                (!r.m_eligible || (r.m_saved && r.m_exact));
        }
        out.flush();
        return ok && out.good() && !m_results.empty();
    }

private:
    friend class c_ee_offline_replay;

    struct s_result
    {
        uint32_t m_entry = 0u;
        uint32_t m_owner = 0u;
        uint64_t m_dispatch = 0u;
        uint32_t m_reason = 0u;
        uint32_t m_pc = 0u;
        uint32_t m_events = 0u;
        uint32_t m_callbacks = 0u;
        uint32_t m_replay_callbacks = 0u;
        bool m_setup = false;
        bool m_trace_complete = false;
        bool m_callback_log_saved = false;
        bool m_eligible = false;
        bool m_saved = false;
        bool m_cpu_equal = false;
        bool m_vu0_equal = false;
        bool m_ram_equal = false;
        bool m_scratch_equal = false;
        bool m_tlb_equal = false;
        bool m_runtime_equal = false;
        bool m_trace_equal = false;
        bool m_exit_equal = false;
        bool m_exact = false;
    };

    struct s_event
    {
        uint64_t m_attempt;
        uint64_t m_slot;
        uint32_t m_pc;
        uint32_t m_opcode;
        uint32_t m_kind;
        uint32_t m_service;
        bool operator==(const s_event&) const = default;
    };

    struct s_callback_record
    {
        uint32_t m_kind;
        uint32_t m_a;
        uint32_t m_b;
        uint32_t m_c;
        uint64_t m_lo;
        uint64_t m_hi;
        uint32_t m_result;
    };

    struct s_observer
    {
        // Bound the capture, but keep long combat traces off the host stack.
        explicit s_observer(size_t capacity = k_trace_capacity)
            : m_events(capacity)
        {
        }

        std::vector<s_event> m_events;
        uint32_t m_count = 0u;
        uint32_t m_callbacks = 0u;
        std::array<s_callback_record, 1024u> m_callback_records{};
        bool m_overflow = false;

        void record(s_callback_record record)
        {
            if (m_callbacks < m_callback_records.size())
            {
                m_callback_records[m_callbacks] = record;
            }
            ++m_callbacks;
        }

        bool complete(uint64_t start, uint64_t end) const
        {
            if (m_overflow || m_count == 0u)
            {
                return false;
            }
            for (uint32_t i = 0u; i < m_count; ++i)
            {
                const auto& event = m_events[i];
                if (event.m_kind > 1u || event.m_attempt < start ||
                    event.m_attempt - start != (event.m_kind == 0u ? 1u : 0u))
                {
                    return false;
                }
                start = event.m_attempt;
            }
            return start == end;
        }

        bool equals(const s_observer& other) const
        {
            if (m_overflow || other.m_overflow || m_count != other.m_count)
            {
                return false;
            }
            for (uint32_t i = 0u; i < m_count; ++i)
            {
                if (!(m_events[i] == other.m_events[i]))
                {
                    return false;
                }
            }
            return true;
        }
    };

    // Only these installed callback pointers/user contexts are ever
    // temporarily replaced. The isolated callbacks always reject.
    struct s_callbacks
    {
        s_observer& m_observer;
        void* m_mmio_user;
        void* m_vu0_user;
        void* m_control_user;
        void* m_timing_user;
        t_ee_mmio_read_callback m_read;
        t_ee_mmio_write_callback m_write;
        t_ee_vu0_sync_callback m_sync;
        t_ee_vu0_sync_callback m_start;
        t_ee_vu0_control_callback m_control;
        t_ee_timing_observer m_timing;
        bool m_forward;

        s_callbacks(const s_ee_runtime& rt, s_observer& observer, bool forward)
            : m_observer(observer), m_mmio_user(rt.m_mmio_user),
              m_vu0_user(rt.m_vu0_user), m_control_user(rt.m_vu0_control_user),
              m_timing_user(rt.m_timing_observer_user), m_read(rt.m_mmio_read),
              m_write(rt.m_mmio_write), m_sync(rt.m_vu0_sync), m_start(rt.m_vu0_start),
              m_control(rt.m_vu0_control), m_timing(rt.m_timing_observer),
              m_forward(forward)
        {
        }

        void install(s_ee_runtime& rt)
        {
            rt.m_mmio_user = this;
            rt.m_vu0_user = this;
            rt.m_vu0_control_user = this;
            rt.m_timing_observer_user = this;
            rt.m_mmio_read = m_read != nullptr ? read : nullptr;
            rt.m_mmio_write = m_write != nullptr ? write : nullptr;
            rt.m_vu0_sync = m_sync != nullptr ? sync : nullptr;
            rt.m_vu0_start = m_start != nullptr ? start : nullptr;
            rt.m_vu0_control = m_control != nullptr ? control : nullptr;
            rt.m_timing_observer = observe;
        }

        void restore(s_ee_runtime& rt) const
        {
            // Never put live callback contexts into the isolated runtime.
            rt.m_mmio_user = m_forward ? m_mmio_user : nullptr;
            rt.m_vu0_user = m_forward ? m_vu0_user : nullptr;
            rt.m_vu0_control_user = m_forward ? m_control_user : nullptr;
            rt.m_timing_observer_user = m_forward ? m_timing_user : nullptr;
            rt.m_mmio_read = m_forward ? m_read : nullptr;
            rt.m_mmio_write = m_forward ? m_write : nullptr;
            rt.m_vu0_sync = m_forward ? m_sync : nullptr;
            rt.m_vu0_start = m_forward ? m_start : nullptr;
            rt.m_vu0_control = m_forward ? m_control : nullptr;
            rt.m_timing_observer = m_forward ? m_timing : nullptr;
        }

        static bool observe(void* user, uint32_t pc, uint32_t opcode, uint32_t kind,
            uint32_t service, uint64_t attempt, uint64_t slot)
        {
            auto& self = *static_cast<s_callbacks*>(user);
            auto& obs = self.m_observer;
            if (obs.m_count < obs.m_events.size())
            {
                obs.m_events[obs.m_count++] = {attempt, slot, pc, opcode, kind, service};
            }
            else
            {
                obs.m_overflow = true;
            }
            return true;
        }

        static bool read(void* user, uint32_t address, uint32_t width, s_ee_u128* value)
        {
            auto& self = *static_cast<s_callbacks*>(user);
            const bool handled = self.m_forward &&
                self.m_read(self.m_mmio_user, address, width, value);
            const s_ee_u128 data = value != nullptr ? *value : s_ee_u128{};
            self.m_observer.record({0u, address, width, 0u,
                data.m_lo, data.m_hi, static_cast<uint32_t>(handled)});
            return handled;
        }

        static bool write(void* user, uint32_t address, uint32_t width, const s_ee_u128* value)
        {
            auto& self = *static_cast<s_callbacks*>(user);
            const s_ee_u128 data = value != nullptr ? *value : s_ee_u128{};
            const bool handled = self.m_forward &&
                self.m_write(self.m_mmio_user, address, width, value);
            self.m_observer.record({1u, address, width, 0u,
                data.m_lo, data.m_hi, static_cast<uint32_t>(handled)});
            return handled;
        }

        static uint32_t sync(void* user, s_ee_cpu_state* cpu, s_ee_vu0_state* vu0,
            uint32_t mode, uint32_t pc)
        {
            auto& self = *static_cast<s_callbacks*>(user);
            const uint32_t result = self.m_forward ?
                self.m_sync(self.m_vu0_user, cpu, vu0, mode, pc) : 1u;
            self.m_observer.record({2u, mode, pc, 0u, 0u, 0u, result});
            return result;
        }

        static uint32_t start(void* user, s_ee_cpu_state* cpu, s_ee_vu0_state* vu0,
            uint32_t mode, uint32_t pc)
        {
            auto& self = *static_cast<s_callbacks*>(user);
            const uint32_t result = self.m_forward ?
                self.m_start(self.m_vu0_user, cpu, vu0, mode, pc) : 1u;
            self.m_observer.record({3u, mode, pc, 0u, 0u, 0u, result});
            return result;
        }

        static uint32_t control(void* user, s_ee_cpu_state* cpu, s_ee_vu0_state* vu0,
            uint32_t reg, uint32_t value, uint32_t pc)
        {
            auto& self = *static_cast<s_callbacks*>(user);
            const uint32_t result = self.m_forward ?
                self.m_control(self.m_control_user, cpu, vu0, reg, value, pc) : 1u;
            self.m_observer.record({4u, reg, value, pc, 0u, 0u, result});
            return result;
        }
    };

    static bool fastmem_valid(const uint8_t* base, uint32_t size, const uint8_t* ram)
    {
        return (base == nullptr && size == 0u) || (base == ram && size == k_ram_size);
    }

    static void copy_scalars(s_ee_runtime& dest, const s_ee_runtime& source)
    {
        dest.m_loop_safepoint_limit = source.m_loop_safepoint_limit;
        dest.m_loop_safepoint_remaining = source.m_loop_safepoint_remaining;
        dest.m_guest_instruction_attempts = source.m_guest_instruction_attempts;
        dest.m_loop_safepoint_yield_enabled = source.m_loop_safepoint_yield_enabled;
        dest.m_reference_instruction_slots = source.m_reference_instruction_slots;
        dest.m_hle_timing_boundaries = source.m_hle_timing_boundaries;
        dest.m_timing_observer_failed = source.m_timing_observer_failed;
        dest.m_idle_probe_state = source.m_idle_probe_state;
        dest.m_idle_probe_hit_pc = source.m_idle_probe_hit_pc;
        dest.m_idle_probe_remaining = source.m_idle_probe_remaining;
        dest.m_perf_control = source.m_perf_control;
        dest.m_cop0_clock_idle = source.m_cop0_clock_idle;
        dest.m_cop0_clock_last = source.m_cop0_clock_last;
        dest.m_cop0_clock_count = source.m_cop0_clock_count;
        dest.m_cop0_clock_compare = source.m_cop0_clock_compare;
        dest.m_cop0_clock_ip7 = source.m_cop0_clock_ip7;
        dest.m_cop0_clock_initialized = source.m_cop0_clock_initialized;
        dest.m_perf_compat_last = source.m_perf_compat_last;
        dest.m_perf_compat_fault = source.m_perf_compat_fault;
        dest.m_last_exception_in_bd_slot = source.m_last_exception_in_bd_slot;
        dest.m_fastmem_word_size = source.m_fastmem_word_size;
        dest.m_fastmem_other_scalar_size = source.m_fastmem_other_scalar_size;
        dest.m_fastmem_quad_size = source.m_fastmem_quad_size;
        dest.m_pcsx2_shadow_eighth_cycles = source.m_pcsx2_shadow_eighth_cycles;
        dest.m_pcsx2_shadow_attempts = source.m_pcsx2_shadow_attempts;
        dest.m_pcsx2_shadow_failed = source.m_pcsx2_shadow_failed;
        dest.m_event_budget_yield_enabled = source.m_event_budget_yield_enabled;
        dest.m_event_budget_slot_deadline = source.m_event_budget_slot_deadline;
        dest.m_perf_counter[0] = source.m_perf_counter[0];
        dest.m_perf_counter[1] = source.m_perf_counter[1];
        dest.m_ee_cycle_scheduler = source.m_ee_cycle_scheduler;
    }

    using t_scalar_snapshot = std::array<uint64_t, 35u>;

    static bool valid_event_boundary(const t_scalar_snapshot& before,
        const t_scalar_snapshot& after)
    {
        // Snapshot indices match scalars() and the offline fixture. A
        // compatibility-clock deadline is immutable within this call.
        return before[26u] == 1u && after[26u] == 1u &&
            before[27u] != 0u && before[27u] == after[27u] &&
            before[4u] < before[27u] && after[4u] >= after[27u] &&
            before[30u] == 2u && after[30u] == 2u &&
            before[31u] == after[31u] &&
            before[32u] == 0u && after[32u] == 0u &&
            before[33u] == 0u && after[33u] == 0u &&
            before[34u] == 0u && after[34u] == 0u &&
            before[6u] == 0u && after[6u] == 0u &&
            before[7u] == 0u && after[7u] == 0u &&
            before[20u] == 0u && after[20u] == 0u &&
            before[21u] == 0u && after[21u] == 0u &&
            before[22u] == 0u && after[22u] == 0u;
    }

    static t_scalar_snapshot scalars(const s_ee_runtime& runtime)
    {
        return {
            static_cast<uint64_t>(runtime.m_loop_safepoint_limit),
            static_cast<uint64_t>(runtime.m_loop_safepoint_remaining),
            static_cast<uint64_t>(runtime.m_guest_instruction_attempts),
            static_cast<uint64_t>(runtime.m_loop_safepoint_yield_enabled),
            static_cast<uint64_t>(runtime.m_reference_instruction_slots),
            static_cast<uint64_t>(runtime.m_hle_timing_boundaries),
            static_cast<uint64_t>(runtime.m_timing_observer_failed),
            static_cast<uint64_t>(runtime.m_idle_probe_state),
            static_cast<uint64_t>(runtime.m_idle_probe_hit_pc),
            static_cast<uint64_t>(runtime.m_idle_probe_remaining),
            static_cast<uint64_t>(runtime.m_perf_control),
            static_cast<uint64_t>(runtime.m_cop0_clock_idle),
            static_cast<uint64_t>(runtime.m_cop0_clock_last),
            static_cast<uint64_t>(runtime.m_cop0_clock_count),
            static_cast<uint64_t>(runtime.m_cop0_clock_compare),
            static_cast<uint64_t>(runtime.m_cop0_clock_ip7),
            static_cast<uint64_t>(runtime.m_cop0_clock_initialized),
            static_cast<uint64_t>(runtime.m_perf_compat_last),
            static_cast<uint64_t>(runtime.m_perf_compat_fault),
            static_cast<uint64_t>(runtime.m_last_exception_in_bd_slot),
            static_cast<uint64_t>(runtime.m_fastmem_word_size),
            static_cast<uint64_t>(runtime.m_fastmem_other_scalar_size),
            static_cast<uint64_t>(runtime.m_fastmem_quad_size),
            static_cast<uint64_t>(runtime.m_pcsx2_shadow_eighth_cycles),
            static_cast<uint64_t>(runtime.m_pcsx2_shadow_attempts),
            static_cast<uint64_t>(runtime.m_pcsx2_shadow_failed),
            static_cast<uint64_t>(runtime.m_event_budget_yield_enabled),
            static_cast<uint64_t>(runtime.m_event_budget_slot_deadline),
            runtime.m_perf_counter[0],
            runtime.m_perf_counter[1],
            static_cast<uint64_t>(runtime.m_ee_cycle_scheduler.source()),
            runtime.m_ee_cycle_scheduler.current_cycle(),
            runtime.m_ee_cycle_scheduler.scheduler_yields(),
            runtime.m_ee_cycle_scheduler.perf_event_capabilities(),
            static_cast<uint64_t>(runtime.m_ee_cycle_scheduler.perf_event_authorization_revoked())
        };
    }

    static std::array<uint32_t, c_ee_tlb::k_entry_count * 5u> tlb_words(const ee_memory& memory)
    {
        std::array<uint32_t, c_ee_tlb::k_entry_count * 5u> result{};
        for (uint32_t i = 0u; i < c_ee_tlb::k_entry_count; ++i)
        {
            s_ee_tlb_entry entry{};
            if (memory.tlb().read(i, &entry))
            {
                result[i * 5u] = 1u;
                result[i * 5u + 1u] = entry.m_page_mask;
                result[i * 5u + 2u] = entry.m_entry_hi;
                result[i * 5u + 3u] = entry.m_entry_lo0;
                result[i * 5u + 4u] = entry.m_entry_lo1;
            }
        }
        return result;
    }

    static bool save_bytes(const std::filesystem::path& path, const void* data, size_t size)
    {
        std::ofstream out(path, std::ios::binary);
        out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        out.flush();
        return out.good();
    }

    bool save_callbacks(const s_result& r, const s_observer& observer) const
    {
        char name[40]{};
        std::snprintf(name, sizeof(name), "callbacks-%08x.csv", r.m_entry);
        std::ofstream out(m_directory / name, std::ios::binary);
        out << "kind,a,b,c,lo,hi,result\n";
        for (size_t i = 0u; i < observer.m_callbacks &&
             i < observer.m_callback_records.size(); ++i)
        {
            const auto& record = observer.m_callback_records[i];
            out << record.m_kind << ',' << record.m_a << ',' << record.m_b << ',' <<
                record.m_c << ',' << record.m_lo << ',' << record.m_hi << ',' <<
                record.m_result << '\n';
        }
        out.flush();
        return out.good() && observer.m_callbacks <= observer.m_callback_records.size();
    }

    bool save_case(const s_result& r, const t_scalar_snapshot& before,
        const t_scalar_snapshot& after, const s_observer& trace,
        const s_ee_cpu_state& before_cpu, const s_ee_cpu_state& after_cpu,
        const s_ee_vu0_state& before_vu0, const s_ee_vu0_state& after_vu0,
        const ee_memory& before_memory, const ee_memory& after_memory) const
    {
        char name[32]{};
        std::snprintf(name, sizeof(name), "entry-%08x", r.m_entry);
        const auto folder = m_directory / name;
        std::error_code error;
        if (!std::filesystem::create_directory(folder, error) || error)
        {
            return false;
        }
        const auto* before_ram = before_memory.read_span(0u, k_ram_size);
        const auto* after_ram = after_memory.read_span(0u, k_ram_size);
        const auto before_tlb = tlb_words(before_memory);
        const auto after_tlb = tlb_words(after_memory);
        bool ok = save_bytes(folder / "cpu-before.bin", &before_cpu, sizeof(before_cpu)) &&
            save_bytes(folder / "cpu-after.bin", &after_cpu, sizeof(after_cpu)) &&
            save_bytes(folder / "vu0-before.bin", &before_vu0, sizeof(before_vu0)) &&
            save_bytes(folder / "vu0-after.bin", &after_vu0, sizeof(after_vu0)) &&
            save_bytes(folder / "runtime-before.bin", before.data(), sizeof(before)) &&
            save_bytes(folder / "runtime-after.bin", after.data(), sizeof(after)) &&
            save_bytes(folder / "tlb-before.bin", before_tlb.data(), sizeof(before_tlb)) &&
            save_bytes(folder / "tlb-after.bin", after_tlb.data(), sizeof(after_tlb)) &&
            save_bytes(folder / "ram-before.bin", before_ram, k_ram_size) &&
            save_bytes(folder / "scratch-before.bin",
                before_memory.read_span(ee_memory::k_scratchpad_base, ee_memory::k_scratchpad_size),
                ee_memory::k_scratchpad_size) &&
            save_bytes(folder / "scratch-after.bin",
                after_memory.read_span(ee_memory::k_scratchpad_base, ee_memory::k_scratchpad_size),
                ee_memory::k_scratchpad_size);
        std::ofstream delta(folder / "ram-after-delta.bin", std::ios::binary);
        for (uint32_t offset = 0u; offset < k_ram_size; offset += k_page_size)
        {
            if (std::memcmp(before_ram + offset, after_ram + offset, k_page_size) != 0)
            {
                const uint32_t page = offset / k_page_size;
                delta.write(reinterpret_cast<const char*>(&page), sizeof(page));
                delta.write(reinterpret_cast<const char*>(after_ram + offset), k_page_size);
            }
        }
        delta.flush();
        std::ofstream events(folder / "trace.csv", std::ios::binary);
        events << "attempt,slot,pc,opcode,kind,service\n";
        for (uint32_t i = 0u; i < trace.m_count; ++i)
        {
            const auto& e = trace.m_events[i];
            events << e.m_attempt << ',' << e.m_slot << ',' << e.m_pc << ',' <<
                e.m_opcode << ',' << e.m_kind << ',' << e.m_service << '\n';
        }
        events.flush();
        return ok && delta.good() && events.good();
    }

    std::filesystem::path m_directory;
    bool m_late = false;
    bool m_event_yield = false;
    std::array<s_target, 8u> m_targets{{
        {0x00178de8u, 0x00178de8u},
        {0x001bd58cu, 0x001bcee0u},
        {0x001c059cu, 0x001bfe50u},
        {0x00102d70u, 0x00102d70u},
        {0x00102e24u, 0x00102d70u},
        {0x00102e5cu, 0x00102d70u},
        {0x0019b1f0u, 0x0019b1f0u},
        {0x0019b45cu, 0x0019b1f0u}
    }};
    std::vector<s_result> m_results;
};

} // namespace ee
