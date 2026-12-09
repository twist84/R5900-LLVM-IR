#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using word = std::uint32_t;
using t_probe = void (*)(word*, const word*, const word*, const word*);

struct s_case
{
    std::string_view name;
    std::string_view policy;
    std::string_view group;
    t_probe probe;
    unsigned lanes;
    unsigned fields;
};

#include "timed_cases.h"

namespace
{
    struct s_sample
    {
        std::array<word, 4> acc, a, b;
    };

    struct s_measurement
    {
        double ns;
        std::uint64_t checksum;
    };

    std::vector<s_sample> make_samples(unsigned count, std::string_view workload)
    {
        std::mt19937 rng(5900);
        std::vector<s_sample> samples(count);
        constexpr std::array<word, 12> edges{
            0, 1, 0x007fffffu, 0x80000000u, 0x807fffffu, 0x00800000u,
            0x7f7fffffu, 0x7f800000u, 0x7fffffffu, 0xffffffffu, 0x3f800000u, 0xbf800000u};
        for (unsigned i = 0; i < count; ++i)
        {
            for (auto* values : {&samples[i].acc, &samples[i].a, &samples[i].b})
            {
                for (auto& value : *values)
                {
                    const word raw = static_cast<word>(rng());
                    value = (raw & 0x807fffffu) | ((110u + static_cast<word>(rng() % 35u)) << 23);
                    if (workload == "mixed" && i % 4u == 0)
                    {
                        value = raw;
                    }
                    else if (workload == "mixed" && i % 4u == 1)
                    {
                        value = edges[rng() % edges.size()];
                    }
                }
            }
        }
        return samples;
    }

    s_measurement measure(const s_case& test, const std::vector<s_sample>& samples,
        unsigned rounds, bool dependent)
    {
        std::uint64_t checksum = 0;
        std::array<word, 16> output{};
        std::array<word, 4> chain{};
        const auto begin = std::chrono::steady_clock::now();
        for (unsigned round = 0; round < rounds; ++round)
        {
            for (std::size_t i = 0; i < samples.size(); ++i)
            {
                const auto& sample = samples[i];
                const bool carry = dependent && (i % 32u != 0);
                const word* acc = sample.acc.data();
                const word* a = sample.a.data();
                const word* b = sample.b.data();
                if (carry)
                {
                    if (test.group == "fma")
                    {
                        acc = chain.data();
                    }
                    else if (test.name == "sqrt")
                    {
                        b = chain.data();
                    }
                    else
                    {
                        a = chain.data();
                    }
                }
                test.probe(output.data(), acc, a, b);
                for (unsigned lane = 0; lane < test.lanes * test.fields; ++lane)
                {
                    checksum += output[lane];
                }
                if (dependent)
                {
                    std::copy_n(output.begin(), test.lanes, chain.begin());
                }
            }
        }
        const auto end = std::chrono::steady_clock::now();
        return {std::chrono::duration<double, std::nano>(end - begin).count() /
            (static_cast<double>(samples.size()) * rounds), checksum};
    }
}

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        return 2;
    }
    const auto samples = static_cast<unsigned>(std::stoul(argv[1]));
    const auto rounds = static_cast<unsigned>(std::stoul(argv[2]));
    if (samples < 1024 || samples > 1000000 || rounds < 1 || rounds > 100)
    {
        return 2;
    }
    std::cout << std::fixed << std::setprecision(6);
    for (const std::string_view workload : {"normal", "mixed"})
    {
        const auto inputs = make_samples(samples, workload);
        for (const bool dependent : {false, true})
        {
            for (std::size_t first = 0; first < std::size(k_cases);)
            {
                std::size_t last = first + 1;
                for (; last < std::size(k_cases) && k_cases[last].name == k_cases[first].name; ++last)
                {
                }
                const auto count = last - first;
                std::vector<std::uint64_t> checksums(count);
                for (std::size_t j = 0; j < count; ++j)
                {
                    (void)measure(k_cases[first + j], inputs, 1, dependent);
                }
                for (unsigned repeat = 0; repeat < 5; ++repeat)
                {
                    for (std::size_t j = 0; j < count; ++j)
                    {
                        const auto index = (j + repeat) % count;
                        const auto& test = k_cases[first + index];
                        const auto result = measure(test, inputs, rounds, dependent);
                        if (repeat != 0 && checksums[index] != result.checksum)
                        {
                            throw std::runtime_error("non-deterministic benchmark checksum");
                        }
                        checksums[index] = result.checksum;
                        std::cout << "{\"case\":\"" << test.name << "\",\"policy\":\"" << test.policy
                            << "\",\"workload\":\"" << workload << "\",\"mode\":\""
                            << (dependent ? "dependent" : "independent") << "\",\"repeat\":" << repeat
                            << ",\"ns_per_call\":" << result.ns << ",\"checksum\":" << result.checksum << "}\n";
                    }
                }
                first = last;
            }
        }
    }
    return 0;
}
