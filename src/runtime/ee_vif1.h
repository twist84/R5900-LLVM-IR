// Adapted from ps2-web-recomp:SDBZ by Samir Nuri (2026), MIT license.
// Upstream license: src/runtime/ps2_webgpu/gs/LICENSE.upstream
#pragma once

#include "ee_gif.h"
#include "ee_vu1.h"
#include "ee_vu1_worker.h"
#include "ee_runtime.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ee
{
// VIF1 state and packet processing adapted from ps2-web-recomp:SDBZ,
// runtime/src/vif.cpp (MIT license, copyright 2026 Samir Nuri).
// LLVM executes the EE guest; VIF1 remains a host-owned PS2 device.
// Unsupported VU execution or VIF stalls never constitute DMA completion.
class c_ee_vif1
{
public:
    // Detached batch descriptors borrow the staged packet's immutable words.
    // Retire the worker before the transaction member is destroyed.
    ~c_ee_vif1() { cancel_deferred(); }

    static constexpr uint32_t k_vif0_register_base = 0x10003800u;
    static constexpr uint32_t k_vif0_fifo_base = 0x10004000u;
    static constexpr uint32_t k_register_base = 0x10003c00u;
    static constexpr uint32_t k_fifo_base = 0x10005000u;
    static constexpr uint32_t k_vu1_code_base = 0x11008000u;
    static constexpr uint32_t k_vu1_data_base = 0x1100c000u;
    static constexpr size_t k_vu1_memory_size = 16384u;

    enum class e_reject : uint32_t
    {
        none,
        invalid_packet,
        unsupported_command,
        unsupported_vu_execution,
        irq_requires_resume,
        missing_path2,
        path2_rejected,
        missing_path1,
        path1_rejected,
        mixed_gif_paths,
        pending_limit,
        mscalf_path3_busy
    };

    struct s_diagnostic
    {
        e_reject m_reason = e_reject::none;
        uint32_t m_code = 0u;
        uint32_t m_pending_words = 0u;
        uint32_t m_commands = 0u;
        uint32_t m_mpg_uploads = 0u;
        uint32_t m_unpack_commands = 0u;
        uint32_t m_direct_qwc = 0u;
        uint32_t m_vu_pc = 0u;
        uint32_t m_vu_lower = 0u;
        uint32_t m_vu_upper = 0u;
        // Lifetime records survive later successful VIF packets. This
        // distinguishes an unreached VU1 from a rejected VU1 command.
        uint64_t m_rejected_batches = 0u;
        e_reject m_first_rejection = e_reject::none;
        uint32_t m_first_rejected_code = 0u;
        // Parsed attempts include retries of a rejected DMA packet.
        uint64_t m_vu_start_attempts = 0u;
        uint64_t m_vu_start_rejections = 0u;
        uint32_t m_last_vu_start_code = 0u;
        uint32_t m_last_rejected_vu_start_code = 0u;
        uint32_t m_last_rejected_vu_pc = 0u;
        uint32_t m_last_rejected_vu_lower = 0u;
        uint32_t m_last_rejected_vu_upper = 0u;
        uint32_t m_last_rejected_vu_steps = 0u;
        s_ee_vu1_issue m_last_rejected_vu_issue{};
        uint32_t m_last_rejected_staged_mpg = 0u;
        uint32_t m_last_rejected_staged_unpack = 0u;
        std::array<uint64_t, 128u> m_committed_opcodes{};
    };

    // A separate controller instance may decode VIF0's common commands.
    // It snapshots and commits the live VU0 memory, never VU1's residency.
    void bind_vu0(s_ee_vu0_state* vu0) { m_vu0 = vu0; }
    void bind_path2(c_ee_gif_path3* path2);
    void bind_path1(c_ee_gif_path3* path1);
    void bind_path3(const c_ee_gif_path3* path3);
    using t_path3_mask = void (*)(void*, bool);
    void bind_path3_mask(void* user, t_path3_mask callback)
    {
        m_mask_user = user;
        m_mask_callback = callback;
    }
    using t_interrupt = void (*)(void*);
    void bind_interrupt(void* user, t_interrupt callback)
    {
        m_interrupt_user = user;
        m_interrupt_callback = callback;
    }
    void set_skip_unchanged_code_commit(bool enabled) { m_skip_unchanged_code_commit = enabled; }
    void set_batch_vu1_launches(bool enabled) { m_batch_vu1_launches = enabled; }
    void set_batch_vu1_limit(uint32_t limit)
    {
        m_batch_vu1_limit = std::clamp(limit, 1u, s_ee_vu1_job::k_max_batch_launches);
    }
    void set_batch_vu1_probe(bool enabled) { m_batch_vu1_probe = enabled; }
    uint64_t batch_probe_launches() const { return m_batch_probe_launches; }
    uint64_t batch_probe_original_eligible() const { return m_batch_probe_original_eligible; }
    uint64_t batch_probe_relaxed_eligible() const { return m_batch_probe_relaxed_eligible; }
    void write_batch_probe(FILE* output) const;
    uint64_t batched_vu1_jobs() const { return m_batched_vu1_jobs; }
    uint64_t batched_vu1_launches() const { return m_batched_vu1_launches; }
    void set_launch_suffix_profile(bool enabled) { m_launch_suffix_profile = enabled; }
    void write_launch_suffix_profile(FILE* output) const;
    void set_reuse_staged_code(bool enabled) { m_reuse_staged_code = enabled; }
    uint64_t staged_code_copies() const { return m_staged_code_copies; }
    uint64_t staged_code_reuses() const { return m_staged_code_reuses; }
    void set_prepare_narrow_unpack(bool enabled) { m_prepare_narrow_unpack = enabled; }
    uint64_t prepared_unpack_commands() const { return m_prepared_unpack_commands; }
    uint64_t prepared_unpack_vectors() const { return m_prepared_unpack_vectors; }
    void reset();
    bool consume(const uint8_t* data, uint32_t qwc);
    const s_diagnostic& diagnostic() const
    {
        return m_diagnostic;
    }

    // Host-side opt-in staged transfer. No guest completion is implied by
    // pending; the caller must serialize conflicting device operations.
    enum class e_deferred_result
    {
        idle,
        pending,
        completed,
        rejected,
        busy
    };
    bool enable_deferred(std::unique_ptr<c_ee_vu1_aot> backend = {},
        bool detailed_profile = false, bool native_overlap_profile = true);
    bool set_worker_host_affinity(uint64_t mask)
    {
        return m_worker != nullptr && m_worker->set_host_affinity(mask);
    }
    bool worker_host_cpu_ticks(uint64_t& ticks)
    {
        return m_worker != nullptr && m_worker->host_cpu_ticks(ticks);
    }
    void native_execution_begin();
    void native_execution_end();
    void write_aot_json(FILE* output) const;
    void write_worker_json(FILE* output) const;
    e_deferred_result begin_deferred(const uint8_t* data, uint32_t qwc);
    e_deferred_result poll_deferred()
    {
        if (m_deferred == nullptr)
        {
            return e_deferred_result::idle;
        }
        ++m_worker_profile.m_poll_calls;
        // Keep the same acquire checkpoint and exact poll accounting.
        if (!m_worker->ready())
        {
            ++m_worker_profile.m_empty_polls;
            return e_deferred_result::pending;
        }
        return resume_deferred(false);
    }
    e_deferred_result wait_deferred();
    bool deferred_busy() const;
    void cancel_deferred();
    bool deferred_worker_ready() const { return m_worker != nullptr && m_worker->ready(); }
    uint64_t deferred_controller_wait_ns() const { return m_worker_profile.m_wait_ns; }
    uint64_t deferred_controller_wait_calls() const { return m_worker_profile.m_wait_calls; }
    uint64_t deferred_collected_jobs() const { return m_worker_profile.m_collected; }

    // Direct COP2 CMSAR1 launch, independent of VIF MSCAL bookkeeping.
    // The caller must first retire any outstanding VIF1 DMA transaction.
    bool run_cmsar1(uint32_t address);
    bool start_cmsar1(uint32_t address);
    bool cmsar1_running() const { return m_cmsar1 != nullptr; }
    e_ee_vu1_slice service_cmsar1(uint32_t pair_budget);
    bool control_vu_break_reset(uint32_t value);

    uint32_t read_register(uint32_t offset) const;
    bool write_register(uint32_t offset, uint32_t value);
    const uint8_t* vu1_data() const;
    const uint8_t* vu1_code() const;

    static bool dma_transfer(void* user, uint32_t channel,
                             const uint8_t* data, uint32_t qwc);
    static bool mmio_read(void* user, uint32_t address,
                          uint32_t width, s_ee_u128* value);
    static bool mmio_write(void* user, uint32_t address,
                           uint32_t width, const s_ee_u128* value);

private:
    // VU1 residency has one owner: the staged or committed machine.
    // VIF command reset preserves this entire value; a full reset clears it.
    // Keeping the memories and execution context together permits an
    // explicit ownership handoff without lending MMIO pointers to a worker.
    struct s_machine_fields
    {
        bool m_vif0 = false;
        bool m_path3_masked = false;
        uint32_t m_stat = 0u;
        uint32_t m_err = 0u;
        uint32_t m_mark = 0u;
        uint32_t m_cycle = 0u;
        uint32_t m_mode = 0u;
        uint32_t m_num = 0u;
        uint32_t m_mask = 0u;
        uint32_t m_code = 0u;
        uint32_t m_itops = 0u;
        uint32_t m_base = 0u;
        uint32_t m_ofst = 0u;
        uint32_t m_tops = 0u;
        uint32_t m_itop = 0u;
        uint32_t m_top = 0u;
        uint32_t m_row[4]{};
        uint32_t m_col[4]{};
        bool m_dbf = false;
        bool m_vu_debug_stopped = false;
        std::vector<uint32_t> m_pending;
        uint32_t m_commands = 0u;
        uint32_t m_mpg_uploads = 0u;
        uint32_t m_unpack_commands = 0u;
        uint32_t m_direct_qwc = 0u;
        std::array<uint64_t, 128u> m_committed_opcodes{};
    };

    struct s_machine : s_machine_fields
    {
        c_ee_vu1_resident_slot m_vu1{};
    };

    struct s_path_range
    {
        uint32_t m_path;
        size_t m_offset;
        size_t m_size;
    };

    // Staging and publication are separate. Only the controller accesses
    // this object; a worker receives a detached resident value and PATH1.
    struct s_transaction
    {
        explicit s_transaction(c_ee_vif1& owner);
        ~s_transaction();
        s_transaction(const s_transaction&) = delete;
        s_transaction& operator=(const s_transaction&) = delete;
        void acquire();
        void release();

        c_ee_vif1& m_owner;
        s_machine m_next{};
        std::vector<uint8_t> m_path1;
        std::vector<uint8_t> m_path2;
        std::vector<s_path_range> m_ranges;
        size_t m_index = 0u;
        size_t m_before1 = 0u;
        size_t m_before2 = 0u;
        uint32_t m_waiting_words = 0u;
        // Input-only decoded vectors; the detached worker never sees this buffer.
        std::array<uint8_t, 256u * 16u> m_prepared_unpack;
        size_t m_prepared_unpack_index = 0u;
        uint32_t m_prepared_unpack_count = 0u;
        s_ee_vu1_issue m_issue{};
        e_reject m_rejection = e_reject::none;
        uint32_t m_rejected_code = 0u;
        bool m_interrupt = false;
        bool m_committed = false;
        bool m_active = false;
        bool m_can_skip_code_commit = false;
        uint64_t m_code_revision = 0u;
    };

    void recycle_transaction(std::unique_ptr<s_transaction>& tx);
    void reject_packet(e_reject reason, uint32_t code);
    bool prepare(s_transaction& tx, const uint8_t* data, uint32_t qwc);
    bool advance(s_transaction& tx, c_ee_vu1_worker* worker);
    void plan_vu1_batch(const s_transaction& tx, s_ee_vu1_job& job, uint32_t words);
    void profile_launch_suffix(const s_transaction& tx);
    void prepare_following_unpack(s_transaction& tx);
    bool apply_prepared_unpack(s_transaction& tx, uint32_t code);
    bool record_command(s_transaction& tx, uint32_t code, uint32_t words);
    bool publish(s_transaction& tx);
    e_deferred_result resume_deferred(bool wait);
    static void complete_vu_start(s_machine& machine);
    void record_native_overlap(uint64_t end)
    {
        if (m_native_interval_start != 0u)
        {
            const auto interval = m_worker->execution_interval();
            const uint64_t finish = interval.second == 0u ? end :
                std::min(end, interval.second);
            finish_native_overlap(interval.first, finish);
        }
    }

    // Called only with timestamps for the current controller-owned job.
    // A known finish or a taken result needs no second atomic snapshot.
    void finish_native_overlap(uint64_t worker_start, uint64_t finish)
    {
        const uint64_t start = std::max(m_native_interval_start, worker_start);
        if (m_native_interval_start != 0u && worker_start != 0u && finish > start)
        {
            m_worker_profile.m_native_overlap_ns += finish - start;
            ++m_worker_profile.m_native_overlap_intervals;
        }
        m_native_interval_start = 0u;
    }
    std::unique_ptr<s_ee_vu1_job> take_worker_job(bool wait);
    void record_worker_job(const s_ee_vu1_job& job, bool discarded);

    // FIFO capacity bounds retained words when command decoding stalls.
    static size_t stalled_fifo_words(const s_machine& machine)
    {
        return machine.m_vif0 ? 32u : 64u;
    }
    static uint32_t command_data_words(const s_machine& machine,
                                       uint32_t code);
    static void unpack(s_machine& machine, uint32_t code,
                       const uint32_t* words);
    static bool execute(s_machine& machine, uint32_t code,
                        const uint32_t* words,
                        std::vector<uint8_t>& path2_bytes,
                        std::vector<uint8_t>& path1_bytes,
                        s_ee_vu1_issue* vu_issue,
                        e_reject* reject);

    s_ee_vu0_state* m_vu0 = nullptr;
    s_machine m_machine{};
    // Track writes to committed code, including writes from a GIF sink
    // during publication. Never skip a copy if the staged snapshot is stale.
    uint64_t m_code_revision = 0u;
    bool m_skip_unchanged_code_commit = false;
    bool m_reuse_staged_code = false;
    bool m_launch_suffix_profile = false;
    bool m_batch_vu1_launches = false;
    uint32_t m_batch_vu1_limit = 8u;
    bool m_batch_vu1_probe = false;
    uint64_t m_batch_probe_launches = 0u;
    uint64_t m_batch_probe_path2_prefix = 0u;
    uint64_t m_batch_probe_original_eligible = 0u;
    uint64_t m_batch_probe_relaxed_eligible = 0u;
    uint64_t m_batch_probe_relaxed_extra = 0u;
    std::array<uint64_t, 138u> m_batch_probe_stops{};
    uint64_t m_batched_vu1_jobs = 0u;
    uint64_t m_batched_vu1_launches = 0u;
    std::array<uint64_t, 129u> m_launch_suffix_counts{};
    uint64_t m_staged_code_copies = 0u;
    uint64_t m_staged_code_reuses = 0u;
    // Direct COP2 launch owns the resident VU1 pipeline independently of DMA.
    std::shared_ptr<s_ee_vu1_execution> m_cmsar1;
    // Host-only transaction storage. Never part of committed VIF state.
    std::vector<uint32_t> m_pending_scratch;
    std::vector<uint8_t> m_path1_scratch;
    std::vector<uint8_t> m_path2_scratch;
    s_diagnostic m_diagnostic{};
    c_ee_gif_path3* m_path2 = nullptr;
    c_ee_gif_path3* m_path1 = nullptr;
    const c_ee_gif_path3* m_path3 = nullptr;
    void* m_mask_user = nullptr;
    t_path3_mask m_mask_callback = nullptr;
    void* m_interrupt_user = nullptr;
    t_interrupt m_interrupt_callback = nullptr;
    // Host timing only. Neither timestamps nor overlap advance guest cycles.
    struct s_worker_profile
    {
        uint64_t m_submitted = 0u;
        uint64_t m_collected = 0u;
        uint64_t m_rejected = 0u;
        uint64_t m_discarded = 0u;
        uint64_t m_host_failures = 0u;
        uint64_t m_pairs = 0u;
        uint64_t m_execution_ns = 0u;
        uint64_t m_queue_ns = 0u;
        uint64_t m_compiled_ns = 0u;
        uint64_t m_compiled_pairs = 0u;
        uint64_t m_xgkick_ns = 0u;
        uint64_t m_wait_ns = 0u;
        uint64_t m_wait_calls = 0u;
        uint64_t m_poll_calls = 0u;
        uint64_t m_empty_polls = 0u;
        uint64_t m_native_overlap_ns = 0u;
        uint64_t m_native_overlap_intervals = 0u;
        uint64_t m_native_pending_boundaries = 0u;
        uint64_t m_native_completed_at_entry = 0u;
        uint64_t m_native_completed_at_exit = 0u;
    } m_worker_profile{};
    bool m_prepare_narrow_unpack = false;
    uint64_t m_prepared_unpack_commands = 0u;
    uint64_t m_prepared_unpack_vectors = 0u;
    bool m_native_overlap_profile = true;
    bool m_native_executing = false;
    uint64_t m_native_interval_start = 0u;
    std::unique_ptr<s_ee_vu1_job> m_spare_job;
    std::unique_ptr<c_ee_vu1_worker> m_worker;
    std::unique_ptr<s_transaction> m_spare_transaction;
    std::unique_ptr<s_transaction> m_deferred;
};
// Keep the common no-pending-job paths visible to the runner optimizer.
// A job submitted by guest MMIO must still see m_native_executing set.
inline void c_ee_vif1::native_execution_begin()
{
    if (m_native_overlap_profile && m_worker != nullptr)
    {
        m_native_executing = true;
        if (m_deferred != nullptr)
        {
            ++m_worker_profile.m_native_pending_boundaries;
            if (m_worker->finished_ns() != 0u)
            {
                // An outstanding transaction can hold an already finished
                // job; no new execution-window intersection is possible.
                ++m_worker_profile.m_native_completed_at_entry;
            }
            else
            {
                m_native_interval_start = c_ee_vu1_worker::clock_ns();
            }
        }
    }
}

inline void c_ee_vif1::native_execution_end()
{
    if (m_native_executing)
    {
        if (m_native_interval_start != 0u)
        {
            const uint64_t finished = m_worker->finished_ns();
            if (finished != 0u)
            {
                // We are already past the worker's finish. Its timestamp
                // is the exact upper bound, so another host clock read
                // cannot contribute to the intersection.
                ++m_worker_profile.m_native_completed_at_exit;
                finish_native_overlap(m_worker->started_ns(), finished);
            }
            else
            {
                record_native_overlap(c_ee_vu1_worker::clock_ns());
            }
        }
        m_native_executing = false;
    }
}

} // namespace ee
