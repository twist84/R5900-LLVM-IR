#pragma once

#include "ee_vu0_sync_admission.h"

#include <array>
#include <cstddef>
#include <cstdio>
#include <initializer_list>
#include <type_traits>

inline bool qualify_vu0_sync_admission()
{
    using namespace llvm;
    static_assert(!std::is_copy_constructible_v<c_vu0_sync_region_admission>);
    static_assert(!std::is_move_constructible_v<c_vu0_sync_region_admission>);
    using result = e_vu0_sync_admission;
    constexpr s_vu0_sync_extent region{0x130000u, 0x130008u, 1u};
    constexpr s_vu0_sync_binding binding{1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};
    constexpr s_vu0_sync_establishment established{true, true, true, region.m_first_pc};
    constexpr s_vu0_sync_offer offer{1u, k_vu0_sync_required_guarantees, binding, region};
    c_vu0_sync_region_admission admission;
    std::size_t checks = 0u;
    bool ok = !admission.granted();
    const auto check = [&](const s_vu0_sync_extent& extent,
        const s_vu0_sync_binding& active,
        const s_vu0_sync_establishment& proof,
        const s_vu0_sync_offer* capability, result expected)
    {
        // Every refusal must clear even a previously granted model state.
        const auto seeded = admission.establish(region, binding, established, &offer);
        const auto actual = admission.establish(extent, active, proof, capability);
        ++checks;
        const bool passed = seeded == result::GRANTED && actual == expected &&
            admission.granted() == (expected == result::GRANTED);
        if (!passed)
        {
            std::fprintf(stderr, "COP2 admission case %zu differs\n", checks);
        }
        ok = passed && ok;
    };
    check(region, binding, established, &offer, result::GRANTED);
    check(region, binding, established, nullptr, result::NO_CAPABILITY);
    for (uint32_t version : {0u, 2u})
    {
        auto bad = offer;
        bad.m_version = version;
        check(region, binding, established, &bad, result::VERSION_MISMATCH);
    }
    for (uint32_t bit = 0u; bit < 8u; ++bit)
    {
        auto bad = offer;
        bad.m_guarantees &= ~(1u << bit);
        check(region, binding, established, &bad, result::EFFECTS_NOT_EXCLUDED);
    }
    auto unknown = offer;
    unknown.m_guarantees |= 1u << 31u;
    check(region, binding, established, &unknown, result::EFFECTS_NOT_EXCLUDED);
    constexpr std::array members{
        &s_vu0_sync_binding::m_invocation, &s_vu0_sync_binding::m_generation,
        &s_vu0_sync_binding::m_cpu, &s_vu0_sync_binding::m_runtime,
        &s_vu0_sync_binding::m_vu, &s_vu0_sync_binding::m_context,
        &s_vu0_sync_binding::m_callback, &s_vu0_sync_binding::m_contract
    };
    for (auto member : members)
    {
        auto changed = binding;
        changed.*member += 1u;
        check(region, changed, established, &offer, result::BINDING_MISMATCH);
        changed.*member = 0u;
        auto bad = offer;
        bad.m_binding = changed;
        check(region, changed, established, &bad, result::BINDING_MISMATCH);
    }
    for (const auto extent : {
        s_vu0_sync_extent{region.m_first_pc, region.m_last_pc, 0u},
        s_vu0_sync_extent{region.m_first_pc, region.m_last_pc, 2u},
        s_vu0_sync_extent{region.m_first_pc, region.m_first_pc, 1u},
        s_vu0_sync_extent{region.m_last_pc, region.m_first_pc, 1u},
        s_vu0_sync_extent{region.m_first_pc, region.m_first_pc + 128u, 1u},
        s_vu0_sync_extent{region.m_first_pc + 1u, region.m_last_pc, 1u},
        s_vu0_sync_extent{region.m_first_pc, region.m_last_pc + 1u, 1u},
        s_vu0_sync_extent{0xfffffffcu, 0u, 1u}
    })
    {
        check(extent, binding, established, &offer, result::INVALID_REGION);
    }
    auto proof = established;
    proof.m_structural_candidate = false;
    check(region, binding, proof, &offer, result::INVALID_REGION);
    proof = established;
    proof.m_original_sync_completed = false;
    check(region, binding, proof, &offer, result::NOT_ESTABLISHED);
    proof = established;
    proof.m_original_instruction_completed = false;
    check(region, binding, proof, &offer, result::NOT_ESTABLISHED);
    proof = established;
    proof.m_completed_pc += 4u;
    check(region, binding, proof, &offer, result::NOT_ESTABLISHED);
    for (const auto extent : {
        s_vu0_sync_extent{region.m_first_pc + 4u, region.m_last_pc, 1u},
        s_vu0_sync_extent{region.m_first_pc, region.m_last_pc + 4u, 1u},
        s_vu0_sync_extent{region.m_first_pc, region.m_last_pc, 2u}
    })
    {
        auto bad = offer;
        bad.m_extent = extent;
        check(region, binding, established, &bad, result::EXTENT_MISMATCH);
    }
    // Boundary: exactly 32 instructions may be offered.
    constexpr s_vu0_sync_extent max_region{region.m_first_pc, region.m_first_pc + 124u, 1u};
    auto max_offer = offer;
    max_offer.m_extent = max_region;
    check(max_region, binding, established, &max_offer, result::GRANTED);
    admission.invalidate();
    ok = !admission.granted() && ok;
    admission.invalidate();
    ok = !admission.granted() && ok;
    std::printf("COP2 admission model: %zu entry decisions; %s\n",
                checks, ok ? "passed" : "failed");
    return ok;
}
