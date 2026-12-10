#include "ee_vu1_aot.h"
#include "ee_vu1_ir.h"
#include "ee_vu1_worker.h"

#include <algorithm>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace
{
constexpr uint32_t k_start = 0x3ff8u;
constexpr uint32_t k_lower_nop = 0x8000033cu;

void pair(ee::t_vu1_code& code, uint32_t pc, uint32_t lo, uint32_t hi)
{
    for (uint32_t i = 0u; i < 4u; ++i)
    {
        code[pc + i] = static_cast<uint8_t>(lo >> (i * 8u));
        code[pc + 4u + i] = static_cast<uint8_t>(hi >> (i * 8u));
    }
}

uint32_t upper(uint32_t op, uint32_t fd, uint32_t fs,
    uint32_t ft, uint32_t mask)
{
    return op | (fd << 6u) | (fs << 11u) | (ft << 16u) | (mask << 21u);
}

ee::t_vu1_code program()
{
    ee::t_vu1_code code{};
    const uint32_t add_vi =
        0x80000030u | (2u << 16u) | (1u << 11u) | (3u << 6u);
    // MULAx writes ACC; following MADD consumes it.
    pair(code, k_start, add_vi, upper(0x3cu, 0x18u >> 2u, 2u, 3u, 15u));
    // Same-pair LQ reads memory while the upper consumes the old VF4.
    pair(code, 0u, 0x01e40001u, upper(0x29u, 5u, 4u, 3u, 15u) | 0x40000000u);
    // E delay slot stores the old VF6 before the simultaneous upper
    // writeback. Native execution must publish these data bytes too.
    pair(code, 8u, (1u << 25u) | (15u << 21u) | (1u << 16u) |
        (6u << 11u), upper(0x3cu, 0x14u >> 2u, 5u, 6u, 15u));
    return code;
}

ee::t_vu1_code branch_program()
{
    ee::t_vu1_code code{};
    const auto branch = [](uint32_t major, uint32_t is, uint32_t it, uint32_t imm)
    {
        return (major << 25u) | (it << 16u) | (is << 11u) | (imm & 0x7ffu);
    };
    constexpr uint32_t k_upper = 0x000002ffu;
    // BAL across the micro-memory boundary; its link is VI6=2049.
    pair(code, k_start, branch(0x21u, 0u, 6u, 4u),
        upper(0x3fu, 0x1fu >> 2u, 2u, 3u, 0u));
    // A memory write in the delay slot must be transactional even when
    // the later JALR target is not in the statically compiled graph.
    pair(code, 0u, (1u << 25u) | (15u << 21u) | (1u << 16u) |
        (6u << 11u), upper(0x3eu, 0x2eu >> 2u, 2u, 3u, 15u));
    pair(code, 8u, branch(0x20u, 0u, 0u, 6u), k_upper | 0x40000000u);
    // Q producer in E delay slot is drained before completion.
    pair(code, 16u, 0x80000000u | (3u << 16u) | (2u << 11u) |
        ((0x38u >> 2u) << 6u) | 0x3cu, k_upper);
    pair(code, 0x20u, branch(0x25u, 2u, 8u, 0u), k_upper);
    // A successful XGKICK in the JALR delay slot must be rolled back
    // if the later indirect target is unknown.
    pair(code, 0x28u, 0x80000000u | (1u << 11u) |
        ((0x6cu >> 2u) << 6u) | 0x3cu, k_upper);
    pair(code, 0x30u, k_lower_nop, k_upper | 0x40000000u);
    pair(code, 0x38u, k_lower_nop, k_upper);
    return code;
}

ee::t_vu1_code efu_program()
{
    ee::t_vu1_code code{};
    uint32_t pc = k_start;
    const auto append = [&](uint32_t lo, uint32_t hi = 0x000002ffu)
    {
        pair(code, pc, lo, hi);
        pc = (pc + 8u) & 0x3fffu;
    };
    const auto special = [](uint32_t index, uint32_t fs, uint32_t ft, uint32_t mask)
    {
        return 0x80000000u | (mask << 21u) | (ft << 16u) |
            (fs << 11u) | ((index >> 2u) << 6u) | 0x3cu | (index & 3u);
    };
    constexpr uint32_t ops[] = {
        0x70u, 0x71u, 0x72u, 0x73u, 0x74u, 0x75u, 0x76u,
        0x78u, 0x79u, 0x7au, 0x7cu, 0x7du, 0x7eu
    };
    uint32_t slot = 0x100u;
    for (uint32_t op : ops)
    {
        // Finite, signed zero, exponent-255 and zero vector cases.
        for (uint32_t source : {2u, 3u, 4u})
        {
            append(special(op, source, 0u, 0u));
            append(special(0x64u, 0u, 16u, 15u)); // previous P
            append(special(0x7bu, 0u, 0u, 0u)); // WAITP
            append(special(0x64u, 0u, 17u, 15u));
            append((1u << 25u) | (15u << 21u) | (16u << 11u) | slot++);
            append((1u << 25u) | (15u << 21u) | (17u << 11u) | slot++);
        }
    }
    // Producers serialize, Q and P overlap, and E drains both.
    append(special(0x73u, 2u, 0u, 0u));
    append(special(0x70u, 3u, 0u, 0u));
    append(special(0x38u, 2u, 3u, 0u), 0x400002ffu);
    append(special(0x7eu, 3u, 0u, 0u));
    return code;
}

struct s_outcome
{
    ee::s_ee_vu1_state m_state{};
    ee::s_ee_vu1_issue m_issue{};
    ee::t_vu1_code m_data{};
    std::vector<uint8_t> m_path1;
    bool m_ok = false;
};

s_outcome run(ee::t_vu1_code code, ee::c_ee_vu1_aot* backend,
    bool branching = false, ee::c_ee_vu1_worker* worker = nullptr,
    bool aligned = false)
{
    ee::c_vu1_aot_binding binding(backend);
    s_outcome result{};
    auto& s = result.m_state;
    s.m_initialized = true;
    s.m_vf[0][3] = 0x3f800000u;
    s.m_vf[2] = {0x3f800000u, 0x80000001u, 0x7fffffffu, 0xbf800000u};
    s.m_vf[3] = {0x40000000u, 0x80000000u, 0x7f7fffffu, 0x3f800000u};
    s.m_vi[1] = 0xfffeu;
    s.m_vi[2] = branching ? 1u : 5u;
    s.m_i = 0x40000000u;
    s.m_acc = {11u, 22u, 33u, 44u};
    s.m_vf[6] = {0x12345678u, 0xabcdef01u, 0xdeadbeefu, 0x01020304u};
    s.m_q = 0x3f800000u;
    s.m_p = 123u;
    s.m_r = 456u;
    s.m_mac = 0x1234u;
    s.m_status = 0x30u;
    s.m_clip = 0x123456u;
    result.m_data.fill(0x5au);
    if (branching)
    {
        // The preceding SQ writes VF6 to quadword 1022; supply an EOP
        // IMAGE tag there and a single payload qword at 1023.
        s.m_vf[6] = {0x00008001u, 0x08000000u, 0u, 0u};
    }
    result.m_path1 = {1u, 2u, 3u, 4u};
    if (worker != nullptr || aligned)
    {
        result.m_path1.resize(16u, 0x5au);
    }
    if (worker != nullptr)
    {
        auto job = std::make_unique<ee::s_ee_vu1_job>();
        job->m_resident->m_state = s;
        job->m_resident->m_code = code;
        job->m_resident->m_data = result.m_data;
        job->m_path1.swap(result.m_path1);
        job->m_address = k_start;
        job->m_top = 123u;
        job->m_itop = 456u;
        if (!worker->submit(job))
        {
            return result;
        }
        job = worker->wait_take();
        if (job == nullptr)
        {
            return result;
        }
        result.m_state = job->m_resident->m_state;
        result.m_data = job->m_resident->m_data;
        result.m_path1.swap(job->m_path1);
        result.m_issue = job->m_issue;
        result.m_ok = job->m_accepted && !job->m_host_failed &&
            job->m_compiled_pairs == job->m_issue.m_steps;
    }
    else
    {
        result.m_ok = ee::c_ee_vu1::run(s, code, result.m_data, k_start, 123u,
            456u, result.m_path1, &result.m_issue);
    }
    return result;
}

bool same(const s_outcome& a, const s_outcome& b)
{
    const auto& x = a.m_state;
    const auto& y = b.m_state;
    const auto& i = a.m_issue;
    const auto& j = b.m_issue;
    return a.m_ok && b.m_ok && x.m_vf == y.m_vf && x.m_vi == y.m_vi &&
        x.m_acc == y.m_acc && x.m_acc_overflow_mask == y.m_acc_overflow_mask && x.m_i == y.m_i && x.m_q == y.m_q &&
        x.m_p == y.m_p && x.m_r == y.m_r && x.m_mac == y.m_mac &&
        x.m_status == y.m_status && x.m_clip == y.m_clip &&
        x.m_tpc == y.m_tpc && x.m_initialized == y.m_initialized &&
        i.m_steps == j.m_steps && i.m_cycles == j.m_cycles &&
        i.m_pc == j.m_pc && i.m_lower == j.m_lower && i.m_upper == j.m_upper &&
        i.m_kick_reject == j.m_kick_reject && a.m_data == b.m_data &&
        a.m_path1 == b.m_path1;
}

ee::t_vu1_code mac_kick_program()
{
    ee::t_vu1_code code{};
    uint32_t pc = k_start;
    const auto append = [&](uint32_t lo, uint32_t hi = 0x000002ffu)
    {
        pair(code, pc, lo, hi);
        pc = (pc + 8u) & 0x3fffu;
    };
    // Stage an EOP tag to qword 4, then two real kicks. Both
    // callbacks occur before the paired upper result retires.
    append((1u << 25u) | (15u << 21u) | (6u << 11u) | 4u,
        upper(0x28u, 7u, 2u, 3u, 15u));
    for (uint32_t i = 0u; i < 12u; ++i)
    {
        append(k_lower_nop, upper(i % 2u == 0u ? 0x2au : 0x28u,
            7u, 2u, 3u, 15u));
    }
    append(0x800006fcu | (1u << 11u), upper(0x28u, 7u, 2u, 3u, 15u));
    for (uint32_t i = 0u; i < 12u; ++i)
    {
        append(k_lower_nop, upper(0x29u, 8u, 2u, 3u, 15u));
    }
    append(0x800006fcu | (2u << 11u), upper(0x2cu, 9u, 2u, 3u, 15u));
    append(k_lower_nop, upper(0x28u, 10u, 2u, 3u, 15u) | 0x40000000u);
    append(k_lower_nop, upper(0x2au, 11u, 2u, 3u, 15u));
    return code;
}

s_outcome mac_kick_input(bool malformed)
{
    s_outcome result{};
    auto& state = result.m_state;
    state.m_initialized = true;
    state.m_vf[0][3] = 0x3f800000u;
    state.m_vf[2] = {0x3f800000u, 0x80000001u, 0x7fffffffu, 0xbf800000u};
    state.m_vf[3] = {0x40000000u, 0x80000000u, 0x7f7fffffu, 0x3f800000u};
    state.m_vf[6] = {0x8000u, 0u, 0u, 0u};
    state.m_vi[1] = 4u;
    state.m_vi[2] = 8u;
    state.m_acc = {0x3f800000u, 0xbf800000u, 0u, 0x7fffffffu};
    state.m_acc_overflow_mask = 1u;
    state.m_mac = 0x1234u;
    state.m_status = 0x30u;
    result.m_data.fill(0xa5u);
    // A zero-loop EOP tag is valid; the second malformed tag has
    // excessive payload length and is rejected after the first kick.
    for (uint32_t i = 0u; i < 16u; ++i)
    {
        result.m_data[8u * 16u + i] = malformed ? uint8_t{0xffu} : uint8_t{0u};
    }
    if (!malformed)
    {
        result.m_data[8u * 16u + 1u] = 0x80u;
    }
    result.m_path1.resize(16u, 0x5au);
    result.m_path1.reserve(48u);
    return result;
}

bool mac_kick_invoke(ee::c_ee_vu1_aot& backend, const ee::t_vu1_code& code,
    s_outcome& result, std::vector<uint32_t>* kicks = nullptr)
{
    result.m_ok = backend.try_run(result.m_state, code, result.m_data,
        k_start, 123u, 456u, result.m_path1, result.m_issue, 0u, kicks);
    return result.m_ok;
}

int mac_kick_qualify(const char* baseline_path, const char* candidate_path)
{
    const auto code = mac_kick_program();
    auto expected = mac_kick_input(false);
    expected.m_ok = ee::c_ee_vu1::run(expected.m_state, code, expected.m_data,
        k_start, 123u, 456u, expected.m_path1, &expected.m_issue);
    if (!expected.m_ok || expected.m_path1.size() != 48u)
    {
        return 1;
    }
    ee::c_ee_vu1_aot backends[2];
    const char* paths[]{baseline_path, candidate_path};
    for (uint32_t pilot = 0u; pilot < 2u; ++pilot)
    {
        auto& backend = backends[pilot];
        std::string error;
        if (!backend.open(paths[pilot], &error) || backend.program_count() != 1u)
        {
            std::fprintf(stderr, "MAC kick library: %s\\n", error.c_str());
            return 1;
        }
        auto accepted = mac_kick_input(false);
        std::vector<uint32_t> kicks;
        if (!mac_kick_invoke(backend, code, accepted, &kicks) ||
            !same(accepted, expected) || kicks != std::vector<uint32_t>{4u, 8u})
        {
            return 1;
        }
        auto refused = mac_kick_input(true);
        const auto original = refused;
        if (mac_kick_invoke(backend, code, refused, &kicks) ||
            kicks != std::vector<uint32_t>{4u, 8u} ||
            !ee::c_vu1_replay_codec::same_state(refused.m_state, original.m_state) ||
            refused.m_data != original.m_data || refused.m_path1 != original.m_path1 ||
            refused.m_issue.m_steps != 0u || backend.native_runs() != 1u ||
            backend.fallback_count(ee::e_vu1_aot_fallback::native_rejected) != 1u)
        {
            return 1;
        }
    }

    // The benchmark times only the real AOT dispatch/transaction,
    // including code admission, staging and kick processing. Prepare
    // identical fresh inputs outside each timed window and verify
    // every output afterwards. Alternate pilot order across repeats.
    constexpr uint32_t k_batch = 32u, k_batches = 16u, k_repeats = 7u;
    using t_clock = std::chrono::steady_clock;
    std::printf("{\"checks\":4,\"invocations_per_sample\":%u,\"samples\":[",
        k_batch * k_batches);
    for (uint32_t repeat = 0u; repeat < k_repeats; ++repeat)
    {
        for (uint32_t order = 0u; order < 2u; ++order)
        {
            const uint32_t pilot = (repeat + order) & 1u;
            auto& backend = backends[pilot];
            uint64_t elapsed_ns = 0u;
            for (uint32_t batch = 0u; batch < k_batches; ++batch)
            {
                std::vector<s_outcome> inputs;
                inputs.reserve(k_batch);
                for (uint32_t i = 0u; i < k_batch; ++i)
                {
                    inputs.push_back(mac_kick_input(false));
                }
                const auto begin = t_clock::now();
                for (auto& input : inputs)
                {
                    mac_kick_invoke(backend, code, input);
                }
                elapsed_ns += static_cast<uint64_t>(std::chrono::duration_cast<
                    std::chrono::nanoseconds>(t_clock::now() - begin).count());
                for (const auto& input : inputs)
                {
                    if (!same(input, expected))
                    {
                        return 1;
                    }
                }
            }
            std::printf("%s{\"repeat\":%u,\"pilot\":%u,\"elapsed_ns\":%llu}",
                repeat == 0u && order == 0u ? "" : ",", repeat, pilot,
                static_cast<unsigned long long>(elapsed_ns));
        }
    }
    for (const auto& backend : backends)
    {
        if (backend.native_runs() != 1u + k_batch * k_batches * k_repeats ||
            backend.fallbacks() != 1u)
        {
            return 1;
        }
    }
    std::puts("]}");
    return 0;
}

ee::t_vu1_code shortcut_program(bool add = false)
{
    ee::t_vu1_code code{};
    if (add)
    {
        pair(code, k_start, k_lower_nop, upper(0x28u, 4u, 2u, 3u, 15u));
        pair(code, 0u, k_lower_nop, upper(0x2cu, 5u, 2u, 3u, 15u) | 0x40000000u);
        pair(code, 8u, k_lower_nop, 0x000002ffu);
        return code;
    }
    // Normal four-lane MUL, followed by an E delay-slot NOP.
    pair(code, k_start, k_lower_nop, upper(0x2au, 4u, 2u, 3u, 15u) | 0x40000000u);
    pair(code, 0u, k_lower_nop, 0x000002ffu);
    return code;
}

s_outcome shortcut_run(const ee::t_vu1_code& code, ee::c_ee_vu1_aot* backend, bool exceptional)
{
    ee::c_vu1_aot_binding binding(backend);
    s_outcome result{};
    auto& state = result.m_state;
    state.m_initialized = true;
    state.m_vf[0][3] = 0x3f800000u;
    // Exactly representable, nonzero ordinary products plus signed zero.
    state.m_vf[2] = {0x3f800000u, 0xc0000000u, 0x40800000u, 0x80000001u};
    state.m_vf[3] = {0x40000000u, 0x40800000u, 0x3f000000u, 0x3f800000u};
    if (exceptional)
    {
        // A nonzero exponent-255 operand and underflow force exact fallback
        // for the whole vector; no host NaN/Inf interpretation is permitted.
        state.m_vf[2][0] = 0x7fffffffu;
        state.m_vf[3][0] = 0x7f7fffffu;
        state.m_vf[2][1] = 0x00800000u;
        state.m_vf[3][1] = 0x00800000u;
    }
    result.m_ok = ee::c_ee_vu1::run(state, code, result.m_data, k_start,
        0u, 0u, result.m_path1, &result.m_issue);
    return result;
}

int shortcut_fixture(const char* mode, const char* path)
{
    ee::c_ee_vu1_aot backend;
    std::string error;
    const bool add = std::strcmp(mode, "shortcut-add-capture") == 0 ||
        std::strcmp(mode, "shortcut-add-run") == 0;
    const auto code = shortcut_program(add);
    if (std::strcmp(mode, "shortcut-capture") == 0 ||
        std::strcmp(mode, "shortcut-add-capture") == 0)
    {
        if (!backend.enable_capture(path, &error))
        {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
        backend.capture(code, k_start);
        return 0;
    }
    if (backend.open_directory(path, &error) != 1u || !error.empty())
    {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    const auto normal = shortcut_run(code, &backend, false);
    const std::array<uint32_t, 4> expected = add ?
        std::array<uint32_t, 4>{0x40400000u, 0x40000000u, 0x40900000u, 0x3f800000u} :
        std::array<uint32_t, 4>{0x40000000u, 0xc1000000u, 0x40000000u, 0x80000000u};
    const std::array<uint32_t, 4> expected_sub{0xbf800000u, 0xc0c00000u, 0x40600000u, 0xbf800000u};
    if (!same(normal, shortcut_run(code, nullptr, false)) ||
        normal.m_state.m_vf[4] != expected ||
        (add && normal.m_state.m_vf[5] != expected_sub) || backend.native_runs() != 1u)
    {
        std::fputs("Native shortcut ordinary multiply failed\n", stderr);
        return 1;
    }
    if (!same(shortcut_run(code, &backend, true), shortcut_run(code, nullptr, true)) ||
        backend.native_runs() != 2u || backend.fallbacks() != 0u)
    {
        std::fputs("Native shortcut exceptional fallback failed\n", stderr);
        return 1;
    }
    std::fputs("VU1 shortcut fixture profile: ", stdout);
    backend.write_json(stdout);
    std::fputc('\n', stdout);
    return 0;
}
} // namespace

// One invocation input is copied before measurement. Replays call the
// native backend directly: a rejected candidate never falls back.
struct s_replay_invocation
{
    ee::s_ee_vu1_state m_state;
    ee::t_vu1_code m_data;
    std::vector<uint8_t> m_path;
    std::vector<uint32_t> m_kicks;
    ee::s_ee_vu1_issue m_issue{};
    bool m_ok = false;
};

s_replay_invocation replay_input(const ee::s_vu1_replay_record& record)
{
    s_replay_invocation result{};
    result.m_state = record.m_before;
    result.m_data = record.m_data_before;
    result.m_path = record.m_path_before;
    // Reserve enough capacity for the captured output before timing.
    result.m_path.reserve(record.m_path_after.size());
    result.m_kicks.reserve(record.m_kicks.size());
    return result;
}

void replay_invoke(const ee::s_vu1_replay_record& record, s_replay_invocation& run,
    ee::c_ee_vu1_aot* native, bool observe_kicks)
{
    if (native != nullptr)
    {
        run.m_ok = native->try_run(run.m_state, record.m_code, run.m_data,
            record.m_pc, record.m_top, record.m_itop, run.m_path, run.m_issue,
            record.m_code_hash, observe_kicks ? &run.m_kicks : nullptr);
    }
    else
    {
        ee::c_vu1_aot_binding binding(nullptr);
        run.m_ok = ee::c_ee_vu1::run(run.m_state, record.m_code, run.m_data,
            record.m_pc, record.m_top, record.m_itop, run.m_path, &run.m_issue);
    }
}

int replay_state(const char* path, const char* library, const char* repeat_text)
{
    // Capturing inside replay would contaminate timing and evidence.
    if (std::getenv("PS2_VU1_REPLAY_CAPTURE") != nullptr ||
        std::getenv("PS2_VU1_MEMO_SHADOW") != nullptr)
    {
        return 2;
    }
    char* end = nullptr;
    const auto parsed = std::strtoul(repeat_text, &end, 10);
    if (end == repeat_text || *end != '\0' || parsed < 1u || parsed > 100000u)
    {
        return 2;
    }
    const auto repeats = static_cast<uint32_t>(parsed);
    ee::s_vu1_replay_record record{};
    if (!ee::c_vu1_replay_codec::read(path, record) ||
        record.m_abi != ee::k_vu1_aot_abi || !record.m_accepted)
    {
        std::fputs("invalid, rejected or ABI-incompatible replay record\n", stderr);
        return 1;
    }
    const bool interpreter = std::strcmp(library, "interpreter") == 0;
    ee::c_ee_vu1_aot backend;
    std::string error;
    if (!interpreter && !backend.open(library, &error))
    {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    auto* native = interpreter ? nullptr : &backend;
    auto check = replay_input(record);
    replay_invoke(record, check, native, true);
    const bool state_match = ee::c_vu1_replay_codec::same_state(check.m_state, record.m_after);
    const bool data_match = check.m_data == record.m_data_after;
    const bool path_match = check.m_path == record.m_path_after;
    const bool issue_match = ee::c_vu1_replay_codec::same_issue(check.m_issue, record.m_issue);
    const bool kick_match = check.m_kicks == record.m_kicks;
    if (!check.m_ok)
    {
        std::fputs("isolated replay rejected (native fallback prohibited)\n", stderr);
        return 1;
    }
    uint64_t elapsed_ns = 0u, pairs = 0u;
    constexpr uint32_t k_batch = 32u;
    using t_clock = std::chrono::steady_clock;
    for (uint32_t offset = 0u; offset < repeats; )
    {
        const auto count = std::min(k_batch, repeats - offset);
        std::vector<s_replay_invocation> batch;
        batch.reserve(count);
        for (uint32_t i = 0u; i < count; ++i)
        {
            batch.push_back(replay_input(record));
        }
        const auto start = t_clock::now();
        for (auto& invocation : batch)
        {
            replay_invoke(record, invocation, native, false);
        }
        elapsed_ns += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            t_clock::now() - start).count());
        for (const auto& invocation : batch)
        {
            if (!invocation.m_ok || !ee::c_vu1_replay_codec::same_state(invocation.m_state, check.m_state) ||
                invocation.m_data != check.m_data || invocation.m_path != check.m_path ||
                !ee::c_vu1_replay_codec::same_issue(invocation.m_issue, check.m_issue))
            {
                std::fputs("isolated replay repetitions diverged\n", stderr);
                return 1;
            }
            pairs += invocation.m_issue.m_steps;
        }
        offset += count;
    }
    const auto u = [](uint64_t value) { return static_cast<unsigned long long>(value); };
    if (native != nullptr && (backend.fallbacks() != 0u || backend.native_runs() != repeats + 1u))
    {
        return 1;
    }
    std::printf("{\"pc\":%u,\"code_fnv1a64\":\"%016llx\",\"ordinal\":%llu,"
        "\"repetitions\":%u,\"elapsed_ns\":%llu,\"pairs\":%llu,\"native_runs\":%llu,"
        "\"fallbacks\":%llu,\"state_match\":%s,\"data_match\":%s,\"path_match\":%s,"
        "\"issue_match\":%s,\"kick_match\":%s}\n",
        record.m_pc, u(record.m_code_hash), u(record.m_ordinal), repeats,
        u(elapsed_ns), u(pairs), u(backend.native_runs()), u(backend.fallbacks()),
        state_match ? "true" : "false", data_match ? "true" : "false", path_match ? "true" : "false",
        issue_match ? "true" : "false", interpreter ? "null" : kick_match ? "true" : "false");
    return 0;
}

bool replay_codec_fixture(const ee::t_vu1_code& code, ee::c_ee_vu1_aot& backend,
    const std::filesystem::path& directory)
{
    // The three-pair straight-line fixture embeds 24 rotated bytes.
    uint64_t hash = UINT64_C(14695981039346656037);
    for (uint32_t i = 0u; i < 24u; ++i)
    {
        hash ^= code[(k_start + i) & 0x3fffu];
        hash *= UINT64_C(1099511628211);
    }
    const std::array<std::pair<uint32_t, uint64_t>, 1> targets{{{k_start, hash}}};
    std::string error;
    if (!backend.enable_replay_capture(directory.string(), targets, &error))
    {
        return false;
    }
    const auto baseline = run(code, nullptr);
    if (!same(run(code, &backend), baseline))
    {
        return false;
    }
    size_t files = 0u;
    for (const auto& item : std::filesystem::directory_iterator(directory))
    {
        ee::s_vu1_replay_record record{};
        if (item.path().extension() != ".vur" ||
            !ee::c_vu1_replay_codec::read(item.path(), record) || !record.m_accepted ||
            record.m_abi != ee::k_vu1_aot_abi || record.m_pc != k_start ||
            record.m_code_hash != hash || record.m_ordinal != 1u || record.m_code != code ||
            record.m_top != 123u || record.m_itop != 456u ||
            !ee::c_vu1_replay_codec::same_state(record.m_after, baseline.m_state) ||
            record.m_data_after != baseline.m_data || record.m_path_after != baseline.m_path1 ||
            !ee::c_vu1_replay_codec::same_issue(record.m_issue, baseline.m_issue))
        {
            return false;
        }
        auto isolated = replay_input(record);
        replay_invoke(record, isolated, nullptr, false);
        if (!isolated.m_ok || !ee::c_vu1_replay_codec::same_state(isolated.m_state, record.m_after) ||
            isolated.m_data != record.m_data_after || isolated.m_path != record.m_path_after ||
            !ee::c_vu1_replay_codec::same_issue(isolated.m_issue, record.m_issue))
        {
            return false;
        }
        isolated = replay_input(record);
        replay_invoke(record, isolated, &backend, true);
        if (!isolated.m_ok || !ee::c_vu1_replay_codec::same_state(isolated.m_state, record.m_after) ||
            isolated.m_data != record.m_data_after || isolated.m_path != record.m_path_after ||
            isolated.m_kicks != record.m_kicks ||
            !ee::c_vu1_replay_codec::same_issue(isolated.m_issue, record.m_issue))
        {
            return false;
        }
        ++files;
        // A truncated record must fail decoding; do not alter the original.
        const auto bad = directory / "truncated.tmp";
        {
            std::ofstream out(bad, std::ios::binary);
            out.put('V');
        }
        ee::s_vu1_replay_record invalid{};
        const bool rejected = !ee::c_vu1_replay_codec::read(bad, invalid);
        std::filesystem::remove(bad);
        if (!rejected)
        {
            return false;
        }
        break;
    }
    return files == 1u;
}

int main(int argc, char** argv)
{
    if (argc == 4 && std::strcmp(argv[1], "mac-kick-emit") == 0)
    {
        const bool pilot = std::strcmp(argv[3], "on") == 0;
        if (!pilot && std::strcmp(argv[3], "off") != 0)
        {
            return 2;
        }
        const auto ir = ee::vu1_aot_module_ir(mac_kick_program(), k_start,
            false, false, pilot ? 256u : 0u);
        if (ir.empty() ||
            (ir.find("; p5q dead MAC packing") != std::string::npos) != pilot)
        {
            return 1;
        }
        std::ofstream output(argv[2], std::ios::binary);
        output << ir;
        output.close();
        return output ? 0 : 1;
    }
    if (argc == 4 && std::strcmp(argv[1], "mac-kick-qualify") == 0)
    {
        return mac_kick_qualify(argv[2], argv[3]);
    }
    if (argc >= 4 && std::strcmp(argv[1], "policy-admission") == 0)
    {
        ee::c_ee_vu1_aot backend;
        std::string error;
        if (!backend.open(argv[2], &error) || backend.program_count() != 1u)
        {
            std::fprintf(stderr, "matching library refused: %s\n", error.c_str());
            return 1;
        }
        for (int i = 3; i < argc; ++i)
        {
            error.clear();
            if (backend.open(argv[i], &error) ||
                error.rfind("VU1 AOT ABI mismatch:", 0u) != 0u ||
                backend.program_count() != 1u || backend.native_runs() != 0u)
            {
                std::fprintf(stderr, "obsolete ABI admission differs: %s\n", error.c_str());
                return 1;
            }
        }
        std::puts("Matching compiled VU1 library admitted; all obsolete ABIs refused");
        return 0;
    }
    if (argc == 5 && std::strcmp(argv[1], "replay-state") == 0)
    {
        return replay_state(argv[2], argv[3], argv[4]);
    }
    if (argc != 3)
    {
        return 2;
    }
    if (std::strcmp(argv[1], "shortcut-capture") == 0 ||
        std::strcmp(argv[1], "shortcut-run") == 0 ||
        std::strcmp(argv[1], "shortcut-add-capture") == 0 ||
        std::strcmp(argv[1], "shortcut-add-run") == 0)
    {
        return shortcut_fixture(argv[1], argv[2]);
    }
    auto code = program();
    ee::c_ee_vu1_aot backend;
    std::string error;
    if (std::strcmp(argv[1], "capture") == 0)
    {
        if (!backend.enable_capture(argv[2], &error))
        {
            return 1;
        }
        const auto baseline = run(code, nullptr);
        if (!same(run(code, &backend), baseline) ||
            !same(run(code, &backend), baseline))
        {
            return 1;
        }
        // Unsupported debug control must be captured but never compiled.
        auto unsupported = code;
        pair(unsupported, k_start, k_lower_nop, 0x100002ffu);
        backend.capture(unsupported, k_start);
        backend.capture(code, k_start);
        const auto branching = branch_program();
        if (!same(run(branching, &backend, true), run(branching, nullptr, true)))
        {
            return 1;
        }
        const auto efu = efu_program();
        if (!same(run(efu, &backend), run(efu, nullptr)))
        {
            return 1;
        }
        size_t files = 0u;
        for (const auto& item : std::filesystem::directory_iterator(argv[2]))
        {
            if (item.path().extension() == ".bin")
            {
                ++files;
            }
        }
        return files == 4u ? 0 : 1;
    }
    if (std::strcmp(argv[1], "run") != 0 ||
        backend.open_directory(argv[2], &error) != 3u || !error.empty())
    {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    if (!same(run(code, &backend), run(code, nullptr)) ||
        backend.native_runs() != 1u)
    {
        return 1;
    }
    // Unreached MPG changes are irrelevant. Replacing a reached word
    // forces fallback, including changes across the wrap boundary.
    auto unrelated = code;
    unrelated[0x100u] ^= 1u;
    if (!same(run(unrelated, &backend), run(unrelated, nullptr)) ||
        backend.native_runs() != 2u)
    {
        return 1;
    }
    auto replaced = code;
    pair(replaced, 0u, k_lower_nop, upper(0x28u, 5u, 4u, 3u, 15u) | 0x40000000u);
    if (!same(run(replaced, &backend), run(replaced, nullptr)) ||
        backend.fallbacks() != 1u || backend.native_runs() != 2u ||
        !same(run(code, &backend), run(code, nullptr)) ||
        backend.native_runs() != 3u)
    {
        return 1;
    }
    const auto branching = branch_program();
    if (!same(run(branching, &backend, true), run(branching, nullptr, true)) ||
        backend.native_runs() != 4u)
    {
        return 1;
    }
    // A dynamic entry that writes memory and later jumps to an unknown
    // target must leave caller state and data entirely unchanged.
    ee::s_ee_vu1_state candidate{};
    candidate.m_initialized = true;
    candidate.m_vf[0][3] = 0x3f800000u;
    candidate.m_vf[6] = {0x00008001u, 0x08000000u, 0u, 0u};
    candidate.m_vi[1] = 0xfffeu;
    candidate.m_vi[2] = 0x100u;
    const auto original = candidate;
    ee::t_vu1_code memory{};
    memory.fill(0xa5u);
    const auto original_memory = memory;
    ee::s_ee_vu1_issue issue{};
    std::vector<uint8_t> path1{1u, 2u, 3u, 4u};
    const auto original_path1 = path1;
    if (backend.try_run(candidate, branching, memory, k_start, 0u, 0u, path1, issue) ||
        candidate.m_vi != original.m_vi || candidate.m_vf != original.m_vf ||
        candidate.m_acc != original.m_acc ||
        candidate.m_acc_overflow_mask != original.m_acc_overflow_mask ||
        candidate.m_i != original.m_i || candidate.m_tpc != original.m_tpc ||
        candidate.m_mac != original.m_mac || candidate.m_status != original.m_status ||
        candidate.m_clip != original.m_clip || candidate.m_q != original.m_q ||
        memory != original_memory || path1 != original_path1 || issue.m_steps != 0u ||
        backend.native_runs() != 4u || backend.fallbacks() != 2u)
    {
        return 1;
    }
    // A malformed tag also rejects without publishing any bytes.
    candidate = original;
    candidate.m_vi[2] = 1u;
    candidate.m_vf[6] = {0x0000ffffu, 0x08000000u, 0u, 0u};
    const auto malformed = candidate;
    if (backend.try_run(candidate, branching, memory, k_start, 0u, 0u, path1, issue) ||
        candidate.m_vf != malformed.m_vf || candidate.m_vi != malformed.m_vi ||
        candidate.m_clip != malformed.m_clip || memory != original_memory ||
        path1 != original_path1 || backend.fallbacks() != 3u)
    {
        return 1;
    }
    // An unrelated change is safe for the dynamic switch too. A
    // changed emitted delay slot still forces the exact-byte fallback.
    const auto misses = std::filesystem::path(argv[2]) / "misses";
    if (!backend.enable_capture(misses.string(), &error, true))
    {
        return 1;
    }
    auto modified = branching;
    modified[0x100u] ^= 1u;
    if (!same(run(modified, &backend, true), run(modified, nullptr, true)) ||
        backend.fallbacks() != 3u || backend.native_runs() != 5u ||
        !std::filesystem::is_empty(misses))
    {
        return 1;
    }
    pair(modified, 0x28u, k_lower_nop, 0x000002ffu);
    if (!same(run(modified, &backend, true), run(modified, nullptr, true)) ||
        backend.fallbacks() != 4u || backend.native_runs() != 5u ||
        std::filesystem::is_empty(misses))
    {
        return 1;
    }
    candidate = original;
    if (backend.try_run(candidate, branching, memory, 0x100u, 0u, 0u, path1, issue))
    {
        return 1;
    }
    candidate.m_initialized = false;
    if (backend.try_run(candidate, branching, memory, k_start, 0u, 0u, path1, issue) ||
        backend.fallback_count(ee::e_vu1_aot_fallback::no_entry) != 1u ||
        backend.fallback_count(ee::e_vu1_aot_fallback::code_mismatch) != 2u ||
        backend.fallback_count(ee::e_vu1_aot_fallback::invalid_state) != 1u ||
        backend.fallback_count(ee::e_vu1_aot_fallback::native_rejected) != 2u ||
        backend.fallbacks() != 6u)
    {
        return 1;
    }
    const auto efu = efu_program();
    if (!same(run(efu, &backend), run(efu, nullptr)) || backend.native_runs() != 6u)
    {
        return 1;
    }
    std::fputs("VU1 AOT synchronous profile: ", stdout);
    backend.write_json(stdout);
    std::fputc('\n', stdout);
    // Native libraries and mutable capture/counter state are exclusively
    // owned by the persistent worker, not the main thread's TLS binding.
    auto owned = std::make_unique<ee::c_ee_vu1_aot>();
    error.clear();
    if (owned->open_directory(argv[2], &error) != 3u || !error.empty())
    {
        return 1;
    }
    ee::c_ee_vu1_worker worker(std::move(owned), true);
    if (!same(run(code, nullptr, false, &worker),
              run(code, nullptr, false, nullptr, true)) ||
        !same(run(branching, nullptr, true, &worker),
              run(branching, nullptr, true, nullptr, true)) ||
        !same(run(efu, nullptr, false, &worker),
              run(efu, nullptr, false, nullptr, true)))
    {
        return 1;
    }
    std::fputs("VU1 AOT worker profile: ", stdout);
    worker.write_aot_json(stdout);
    std::fputc('\n', stdout);
    if (!replay_codec_fixture(code, backend, std::filesystem::path(argv[2]) / "replay-fixture"))
    {
        std::fputs("VU1 replay capture fixture failed\n", stderr);
        return 1;
    }
    std::puts("VU1 AOT native dispatch, scalar pipelines, PATH1 rollback, worker parity and replay capture: PASS");
    return 0;
}
