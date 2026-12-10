#pragma once

#include <cstdint>

namespace llvm
{
// Internal test model only: identity values are opaque tokens, not a
// runtime ABI, actual pointer conversion, or proof derived from idleness.
struct s_vu0_sync_binding
{
    uint64_t m_invocation = 0u;
    uint64_t m_generation = 0u;
    uint64_t m_cpu = 0u;
    uint64_t m_runtime = 0u;
    uint64_t m_vu = 0u;
    uint64_t m_context = 0u;
    uint64_t m_callback = 0u;
    uint64_t m_contract = 0u;

    constexpr bool complete() const
    {
        return m_invocation != 0u && m_generation != 0u && m_cpu != 0u &&
            m_runtime != 0u && m_vu != 0u && m_context != 0u &&
            m_callback != 0u && m_contract != 0u;
    }

    constexpr bool operator==(const s_vu0_sync_binding&) const = default;
};

enum e_vu0_sync_guarantee : uint32_t
{
    VU0_SYNC_NO_MICRO_OR_NORMALIZATION = 1u << 0u,
    VU0_SYNC_NO_PENDING_PIPELINE = 1u << 1u,
    VU0_SYNC_NO_CMSAR1 = 1u << 2u,
    VU0_SYNC_NO_SCHEDULER_OR_WORKER_EFFECT = 1u << 3u,
    VU0_SYNC_NO_OBSERVER_OR_COUNTER_EFFECT = 1u << 4u,
    VU0_SYNC_STABLE_BINDING = 1u << 5u,
    VU0_SYNC_NO_FAILURE = 1u << 6u,
    VU0_SYNC_NO_OTHER_EFFECT = 1u << 7u
};

constexpr uint32_t k_vu0_sync_required_guarantees =
    VU0_SYNC_NO_MICRO_OR_NORMALIZATION | VU0_SYNC_NO_PENDING_PIPELINE |
    VU0_SYNC_NO_CMSAR1 | VU0_SYNC_NO_SCHEDULER_OR_WORKER_EFFECT |
    VU0_SYNC_NO_OBSERVER_OR_COUNTER_EFFECT | VU0_SYNC_STABLE_BINDING |
    VU0_SYNC_NO_FAILURE | VU0_SYNC_NO_OTHER_EFFECT;

struct s_vu0_sync_extent
{
    uint32_t m_first_pc = 0u;
    uint32_t m_last_pc = 0u; // inclusive
    uint32_t m_mode = 0u;

    constexpr bool operator==(const s_vu0_sync_extent&) const = default;
};

struct s_vu0_sync_offer
{
    uint32_t m_version = 0u;
    uint32_t m_guarantees = 0u;
    s_vu0_sync_binding m_binding{};
    s_vu0_sync_extent m_extent{};
};

struct s_vu0_sync_establishment
{
    bool m_structural_candidate = false;
    bool m_original_sync_completed = false;
    bool m_original_instruction_completed = false;
    uint32_t m_completed_pc = 0u;
};

enum class e_vu0_sync_admission
{
    GRANTED,
    INVALID_REGION,
    NOT_ESTABLISHED,
    NO_CAPABILITY,
    VERSION_MISMATCH,
    BINDING_MISMATCH,
    EXTENT_MISMATCH,
    EFFECTS_NOT_EXCLUDED
};

// The result belongs only to the current bounded region. There is no
// automatic regrant, and UNKNOWN means retain the original callback.
class c_vu0_sync_region_admission
{
public:
    constexpr c_vu0_sync_region_admission() = default;
    c_vu0_sync_region_admission(const c_vu0_sync_region_admission&) = delete;
    c_vu0_sync_region_admission& operator=(const c_vu0_sync_region_admission&) = delete;

    constexpr e_vu0_sync_admission establish(
        const s_vu0_sync_extent& region,
        const s_vu0_sync_binding& binding,
        const s_vu0_sync_establishment& established,
        const s_vu0_sync_offer* offer)
    {
        invalidate();
        // First pilot is bounded to 32 instructions, mode FINISH_TO_E (1).
        if (!established.m_structural_candidate || region.m_mode != 1u ||
            ((region.m_first_pc | region.m_last_pc) & 3u) != 0u ||
            region.m_last_pc <= region.m_first_pc ||
            region.m_last_pc - region.m_first_pc > 31u * 4u)
        {
            return e_vu0_sync_admission::INVALID_REGION;
        }
        if (!established.m_original_sync_completed ||
            !established.m_original_instruction_completed ||
            established.m_completed_pc != region.m_first_pc)
        {
            return e_vu0_sync_admission::NOT_ESTABLISHED;
        }
        if (offer == nullptr)
        {
            return e_vu0_sync_admission::NO_CAPABILITY;
        }
        if (offer->m_version != 1u)
        {
            return e_vu0_sync_admission::VERSION_MISMATCH;
        }
        if (!binding.complete() || offer->m_binding != binding)
        {
            return e_vu0_sync_admission::BINDING_MISMATCH;
        }
        if (offer->m_extent != region)
        {
            return e_vu0_sync_admission::EXTENT_MISMATCH;
        }
        if (offer->m_guarantees != k_vu0_sync_required_guarantees)
        {
            return e_vu0_sync_admission::EFFECTS_NOT_EXCLUDED;
        }
        m_granted = true;
        return e_vu0_sync_admission::GRANTED;
    }

    constexpr bool granted() const
    {
        return m_granted;
    }

    // Region completion, resume, callback/state replacement or any other
    // unproved effect must call this before another guest instruction.
    constexpr void invalidate()
    {
        m_granted = false;
    }

private:
    bool m_granted = false;
};
}
