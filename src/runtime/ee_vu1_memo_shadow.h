#pragma once

#include "ee_vu1.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <functional>
#include <iterator>
#include <list>
#include <string>
#include <unordered_map>
#include <utility>

namespace ee
{
// Host-only shadow cache. Keys and outputs are compared byte for byte;
// hash equality is never considered sufficient. No execution is bypassed.
class c_vu1_memo_shadow
{
public:
    using t_clock = std::chrono::steady_clock;
    using t_data = std::array<uint8_t, c_ee_vu1::k_memory_size>;
    static constexpr std::array<size_t, 4> k_capacities{16u, 64u, 256u, 1024u};
    static constexpr size_t k_payload_budget = 64u * 1024u * 1024u;
    static constexpr size_t k_entry_budget = 128u * 1024u;

    c_vu1_memo_shadow() = default;
    c_vu1_memo_shadow(const c_vu1_memo_shadow&) = delete;
    c_vu1_memo_shadow& operator=(const c_vu1_memo_shadow&) = delete;

    static uint64_t elapsed(t_clock::time_point start)
    {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            t_clock::now() - start).count());
    }

    template<typename T>
    static void append(std::string& bytes, const T& value)
    {
        bytes.append(reinterpret_cast<const char*>(&value), sizeof(value));
    }

    static void append_state(std::string& bytes, const s_ee_vu1_state& state)
    {
        // Serialize named fields, never struct padding.
        for (const auto& vf : state.m_vf)
        {
            for (const auto lane : vf)
            {
                append(bytes, lane);
            }
        }
        for (const auto vi : state.m_vi)
        {
            append(bytes, vi);
        }
        for (const auto lane : state.m_acc)
        {
            append(bytes, lane);
        }
        for (const auto scalar : {state.m_i, state.m_q, state.m_p, state.m_r,
            state.m_mac, state.m_status, state.m_clip, state.m_tpc,
            state.m_acc_overflow_mask, static_cast<uint32_t>(state.m_initialized)})
        {
            append(bytes, scalar);
        }
    }

    static std::string input(const s_ee_vu1_state& state, const t_data& data,
        uint32_t top, uint32_t itop, size_t path_size, bool full_state)
    {
        std::string bytes;
        bytes.reserve(data.size() + 640u);
        append(bytes, top);
        append(bytes, itop);
        append(bytes, static_cast<uint64_t>(path_size));
        bytes.append(reinterpret_cast<const char*>(data.data()), data.size());
        if (full_state)
        {
            append_state(bytes, state);
        }
        return bytes;
    }

    static std::string output(const s_ee_vu1_state& state, const t_data& data,
        uint32_t steps, uint32_t cycles, uint32_t pc,
        const std::vector<uint32_t>& kicks, const std::vector<uint8_t>& path,
        size_t path_before)
    {
        std::string bytes;
        bytes.reserve(data.size() + 640u);
        append_state(bytes, state);
        append(bytes, steps);
        append(bytes, cycles);
        append(bytes, pc);
        append(bytes, static_cast<uint64_t>(kicks.size()));
        for (const auto address : kicks)
        {
            append(bytes, address);
        }
        bytes.append(reinterpret_cast<const char*>(data.data()), data.size());
        const auto suffix = path.size() - path_before;
        append(bytes, static_cast<uint64_t>(suffix));
        if (suffix != 0u)
        {
            bytes.append(reinterpret_cast<const char*>(path.data() + path_before), suffix);
        }
        return bytes;
    }

    void observe(std::string key, const std::string& result, uint64_t native_ns)
    {
        ++m_attempts;
        m_native_ns += native_ns;
        const auto start = t_clock::now();
        const auto hash = std::hash<std::string>{}(key);
        const auto range = m_index.equal_range(hash);
        auto found = m_entries.end();
        for (auto it = range.first; it != range.second; ++it)
        {
            if (it->second->m_key == key)
            {
                found = it->second;
                break;
            }
        }
        m_lookup_ns += elapsed(start);
        const auto bookkeeping = t_clock::now();
        if (found != m_entries.end())
        {
            // Stack distance gives simultaneous count-limited LRU estimates.
            // Payload eviction can make these conservative lower bounds.
            size_t rank = 1u;
            for (auto it = m_entries.begin(); it != found; ++it)
            {
                ++rank;
            }
            const bool verified = found->m_result == result;
            for (size_t i = 0; i < k_capacities.size(); ++i)
            {
                if (rank <= k_capacities[i])
                {
                    ++m_hits[i];
                    if (verified)
                    {
                        ++m_verified[i];
                        m_verified_ns[i] += native_ns;
                        m_verified_bytes[i] += result.size();
                    }
                }
            }
            if (!verified)
            {
                ++m_mismatches;
            }
            else
            {
                m_entries.splice(m_entries.begin(), m_entries, found);
                m_bookkeeping_ns += elapsed(bookkeeping);
                return;
            }
            erase(found);
        }
        if (key.size() + result.size() > k_entry_budget)
        {
            ++m_oversize;
        }
        else
        {
            while (!m_entries.empty() && (m_entries.size() >= k_capacities.back() ||
                m_payload_bytes + key.size() + result.size() > k_payload_budget))
            {
                if (m_entries.size() < k_capacities.back())
                {
                    ++m_payload_evictions;
                }
                erase(std::prev(m_entries.end()));
            }
            m_payload_bytes += key.size() + result.size();
            m_entries.push_front({hash, std::move(key), result});
            m_index.emplace(hash, m_entries.begin());
            if (m_entries.size() > m_peak_entries)
            {
                m_peak_entries = m_entries.size();
            }
        }
        m_bookkeeping_ns += elapsed(bookkeeping);
    }

    void write_json(FILE* output) const
    {
        const auto u = [](uint64_t n) { return static_cast<unsigned long long>(n); };
        std::fprintf(output,
            "{\"attempts\":%llu,\"native_exclusive_ns\":%llu,\"lookup_ns\":%llu,"
            "\"bookkeeping_ns\":%llu,\"mismatches\":%llu,\"oversize\":%llu,"
            "\"payload_evictions\":%llu,\"peak_entries\":%zu,\"resident_payload_bytes\":%zu,\"capacities\":[",
            u(m_attempts), u(m_native_ns), u(m_lookup_ns), u(m_bookkeeping_ns),
            u(m_mismatches), u(m_oversize), u(m_payload_evictions), m_peak_entries, m_payload_bytes);
        for (size_t i = 0; i < k_capacities.size(); ++i)
        {
            std::fprintf(output, "%s{\"entries\":%zu,\"key_hits\":%llu,\"verified_hits\":%llu,"
                "\"verified_native_ns\":%llu,\"verified_output_bytes\":%llu}",
                i == 0u ? "" : ",", k_capacities[i], u(m_hits[i]), u(m_verified[i]),
                u(m_verified_ns[i]), u(m_verified_bytes[i]));
        }
        std::fputs("]}", output);
    }

    uint64_t hits(size_t i) const { return m_hits[i]; }
    uint64_t verified(size_t i) const { return m_verified[i]; }
    uint64_t mismatches() const { return m_mismatches; }

private:
    struct s_entry
    {
        size_t m_hash;
        std::string m_key;
        std::string m_result;
    };
    using t_entries = std::list<s_entry>;
    void erase(t_entries::iterator entry)
    {
        const auto range = m_index.equal_range(entry->m_hash);
        for (auto it = range.first; it != range.second; ++it)
        {
            if (it->second == entry)
            {
                m_index.erase(it);
                break;
            }
        }
        m_payload_bytes -= entry->m_key.size() + entry->m_result.size();
        m_entries.erase(entry);
    }
    t_entries m_entries;
    std::unordered_multimap<size_t, t_entries::iterator> m_index;
    size_t m_payload_bytes = 0u;
    size_t m_peak_entries = 0u;
    uint64_t m_attempts = 0u, m_native_ns = 0u, m_lookup_ns = 0u;
    uint64_t m_bookkeeping_ns = 0u, m_mismatches = 0u, m_oversize = 0u;
    uint64_t m_payload_evictions = 0u;
    std::array<uint64_t, 4> m_hits{}, m_verified{}, m_verified_ns{}, m_verified_bytes{};
};

struct s_vu1_memo_profile
{
    c_vu1_memo_shadow m_full;
    // Deliberately unsafe projection for discovery only: omit register
    // state and validate complete outputs. Never an execution admission key.
    c_vu1_memo_shadow m_data_only;
    uint64_t m_snapshot_ns = 0u;
    uint64_t m_output_ns = 0u;
    uint64_t m_rejected = 0u;
};
} // namespace ee
