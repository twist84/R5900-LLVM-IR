#include "ee_vu_fmac_fp.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

using word = std::uint32_t;
using t_probe = void (*)(word*, const word*, const word*, const word*);
using t_lanes = std::array<word, 4>;
using t_output = std::array<word, 16>;

struct s_case
{
    const char* name;
    t_probe strict;
    t_probe approximate;
    unsigned lanes;
    unsigned op;
    bool cop1;
    bool broadcast;
};

#include "fmac_cases.h"

struct s_input
{
    t_lanes acc, a, b;
};

word next(word& seed)
{
    seed ^= seed << 13u;
    seed ^= seed >> 17u;
    seed ^= seed << 5u;
    return seed;
}

unsigned fields(const s_case& c)
{
    return c.cop1 && c.op == 2u ? 3u : 4u;
}

t_output reference(const s_case& c, const s_input& input)
{
    using namespace ee::vu_fmac_fp;
    t_output result{};
    for (unsigned lane = 0; lane < c.lanes; ++lane)
    {
        const auto a = input.a[lane];
        const auto b = input.b[c.broadcast ? 0u : lane];
        const auto p = mul(a, b);
        auto value = p;
        word extra = 0u;
        if (c.op != 2u)
        {
            const auto m = mac(input.acc[lane], a, b, c.op == 4u, false);
            value = m.m_final;
            extra = c.cop1 ? static_cast<word>(p.m_underflow) : m.m_sticky;
        }
        result[lane] = value.m_bits;
        result[c.lanes + lane] = value.m_overflow;
        result[2u * c.lanes + lane] = value.m_underflow;
        result[3u * c.lanes + lane] = extra;
    }
    return result;
}

std::vector<s_input> corpus(unsigned count, bool broadcast, unsigned op)
{
    std::vector<s_input> inputs(count);
    word seed = 5900u;
    constexpr std::array<word, 12> edge{0u, 1u, 0x80000000u, 0x007fffffu,
        0x00800000u, 0x00800001u, 0x3f800000u, 0x3f800001u, 0x7f7fffffu,
        0x7f800000u, 0x7fffffffu, 0xffffffffu};
    for (unsigned i = 0; i < count; ++i)
    {
        auto& in = inputs[i];
        for (unsigned lane = 0; lane < 4; ++lane)
        {
            in.a[lane] = next(seed);
            in.b[lane] = next(seed);
            in.acc[lane] = next(seed);
            if (i < edge.size() * edge.size())
            {
                in.a[lane] = edge[i / edge.size()];
                in.b[lane] = edge[i % edge.size()];
            }
            else if (i % 3u != 0u)
            {
                in.a[lane] = (in.a[lane] & 0x807fffffu) | 0x3f800000u;
                in.b[lane] = (in.b[lane] & 0x807fffffu) | 0x3f800000u;
                in.acc[lane] = (in.acc[lane] & 0x807fffffu) | 0x3f800000u;
            }
        }
        if (op != 2u && i % 3u == 2u)
        {
            for (unsigned lane = 0; lane < 4; ++lane)
            {
                const auto p = ee::vu_fmac_fp::mul(in.a[lane], in.b[broadcast ? 0u : lane]);
                in.acc[lane] = p.m_bits ^ (op == 3u ? 0x80000000u : 0u);
            }
        }
    }
    return inputs;
}

bool qualify(const s_case& c, const std::vector<s_input>& inputs)
{
    std::uint64_t changed = 0, flags = 0, signs = 0, extra = 0, max_steps = 0;
    std::uint64_t cancellations = 0;
    for (const auto& input : inputs)
    {
        t_output strict{}, approximate{};
        c.strict(strict.data(), input.acc.data(), input.a.data(), input.b.data());
        c.approximate(approximate.data(), input.acc.data(), input.a.data(), input.b.data());
        const auto expected = reference(c, input);
        if (!std::equal(strict.begin(), strict.begin() + fields(c) * c.lanes, expected.begin()))
        {
            std::fprintf(stderr, "%s: strict compiled/reference mismatch\n", c.name);
            return false;
        }
        for (unsigned lane = 0; lane < c.lanes; ++lane)
        {
            const auto a = strict[lane], b = approximate[lane];
            changed += a != b;
            signs += ((a ^ b) >> 31u) != 0u;
            const bool range = strict[c.lanes + lane] != approximate[c.lanes + lane] ||
                strict[2u * c.lanes + lane] != approximate[2u * c.lanes + lane];
            flags += range;
            if (fields(c) == 4u)
            {
                extra += strict[3u * c.lanes + lane] != approximate[3u * c.lanes + lane];
            }
            const auto am = a & 0x7fffffffu, bm = b & 0x7fffffffu;
            if (c.op != 2u && am == 0u && bm != 0u)
            {
                ++cancellations;
            }
            max_steps = std::max(max_steps, static_cast<std::uint64_t>(
                am > bm ? am - bm : bm - am));
            if (c.op == 2u && (((a ^ b) >> 31u) != 0u ||
                (!range && (bm < am || bm - am > 1u))))
            {
                std::fprintf(stderr, "%s: compiled approximate product bound failed\n", c.name);
                return false;
            }
        }
    }
    std::printf("{\"case\":\"%s\",\"lanes_tested\":%llu,\"changed\":%llu,"
        "\"range_changed\":%llu,\"sign_changed\":%llu,\"extra_changed\":%llu,"
        "\"max_magnitude_encoding_steps\":%llu,\"zero_cancellation_changed\":%llu}\n",
        c.name, static_cast<unsigned long long>(inputs.size() * c.lanes),
        static_cast<unsigned long long>(changed), static_cast<unsigned long long>(flags),
        static_cast<unsigned long long>(signs), static_cast<unsigned long long>(extra),
        static_cast<unsigned long long>(max_steps), static_cast<unsigned long long>(cancellations));
    return true;
}

struct s_timing
{
    double ns_per_call;
    std::uint64_t checksum;
};

s_timing measure(t_probe probe, const s_case& c, const std::vector<s_input>& inputs,
    unsigned rounds, bool dependent)
{
    using clock = std::chrono::steady_clock;
    std::uint64_t checksum = 0;
    t_output output{};
    t_lanes chain{};
    const auto start = clock::now();
    for (unsigned r = 0; r < rounds; ++r)
    {
        for (std::size_t i = 0; i < inputs.size(); ++i)
        {
            const auto& in = inputs[i];
            if (i % 32u == 0u)
            {
                chain = in.a;
            }
            const auto* a = dependent && c.op == 2u ? chain.data() : in.a.data();
            const auto* acc = dependent && c.op != 2u ? chain.data() : in.acc.data();
            probe(output.data(), acc, a, in.b.data());
            if (dependent)
            {
                for (unsigned lane = 0; lane < c.lanes; ++lane)
                {
                    chain[lane] = output[lane];
                }
            }
            for (unsigned field = 0; field < fields(c) * c.lanes; ++field)
            {
                checksum += output[field];
            }
        }
    }
    const auto elapsed = std::chrono::duration<double, std::nano>(clock::now() - start).count();
    return {elapsed / (rounds * static_cast<double>(inputs.size())), checksum};
}

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        return 2;
    }
    const auto count = static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10));
    const auto rounds = static_cast<unsigned>(std::strtoul(argv[2], nullptr, 10));
    if (count < 1024u || count > 1000000u || rounds == 0u || rounds > 100u)
    {
        return 2;
    }
    for (const auto& c : k_cases)
    {
        const auto inputs = corpus(count, c.broadcast, c.op);
        if (!qualify(c, inputs))
        {
            return 1;
        }
        for (bool dependent : {false, true})
        {
            // Warm both arms and alternate measurement order. Report every
            // repeat, not a single favourable timing or an absolute CPU claim.
            (void)measure(c.strict, c, inputs, 1u, dependent);
            (void)measure(c.approximate, c, inputs, 1u, dependent);
            for (unsigned repeat = 0; repeat < 5u; ++repeat)
            {
                s_timing strict{}, approximate{};
                if (repeat % 2u == 0u)
                {
                    strict = measure(c.strict, c, inputs, rounds, dependent);
                    approximate = measure(c.approximate, c, inputs, rounds, dependent);
                }
                else
                {
                    approximate = measure(c.approximate, c, inputs, rounds, dependent);
                    strict = measure(c.strict, c, inputs, rounds, dependent);
                }
                std::printf("{\"case\":\"%s\",\"mode\":\"%s\",\"repeat\":%u,"
                    "\"strict_ns_per_call\":%.6f,\"approximate_ns_per_call\":%.6f,"
                    "\"strict_checksum\":%llu,\"approximate_checksum\":%llu}\n",
                    c.name, dependent ? "dependent" : "independent", repeat,
                    strict.ns_per_call, approximate.ns_per_call,
                    static_cast<unsigned long long>(strict.checksum),
                    static_cast<unsigned long long>(approximate.checksum));
            }
        }
    }
    return 0;
}
