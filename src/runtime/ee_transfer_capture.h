#pragma once

#include "ee_terminal_transfer_feedback.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <tuple>

namespace ee
{

// Host-only capture. No pointer or host address is persisted. Library IDs
// identify the original (1) and executable patch (2) arms of the run;
// an external replay manifest must authenticate their DLL hashes.
class c_ee_transfer_capture
{
public:
    static constexpr std::size_t k_max_rows = 262144u;

    void begin(uint64_t dispatch, uint64_t attempts)
    {
        if (m_first_seen == 0u)
        {
            m_first_seen = dispatch;
        }
        m_last_seen = dispatch;
        m_classifier.reset(false);
        m_start = attempts;
        m_last = attempts;
        m_native_events = 0u;
        m_observation_valid = true;
        m_armed = true;
    }

    static bool observe(void* user, uint32_t pc, uint32_t opcode, uint32_t kind,
        uint32_t, uint64_t attempt, uint64_t)
    {
        auto& self = *static_cast<c_ee_transfer_capture*>(user);
        if (self.m_armed)
        {
            if (kind == 0u)
            {
                ++self.m_native_events;
            }
            if (kind > 1u || attempt < self.m_last ||
                attempt - self.m_last != (kind == 0u ? 1u : 0u))
            {
                self.m_observation_valid = false;
            }
            self.m_last = attempt;
            self.m_classifier.observe(pc, opcode, kind, attempt);
        }
        return true;
    }

    void finish(uint32_t entry, uint32_t source_library, uint32_t source_owner,
        uint32_t pc, uint32_t out_pc, uint32_t reason, uint32_t status,
        uint32_t count, uint64_t attempts, uint32_t target_library,
        uint32_t target_owner)
    {
        m_armed = false;
        ++m_boundaries;
        if (count == 0u)
        {
            ++m_no_dispatch;
            ++m_unverified;
        }
        else if (count != 1u || pc != out_pc)
        {
            ++m_boundary_mismatch;
            ++m_unverified;
        }
        else if (!m_observation_valid || attempts < m_start || attempts != m_last ||
            m_native_events != attempts - m_start || m_native_events == 0u)
        {
            ++m_observation_gap;
            ++m_unverified;
        }
        else if (const auto transfer = m_classifier.finish(pc, reason, status, count))
        {
            // Source owner is known only for an actual resolved direct
            // entry. Target owner means lookup candidate, not admission.
            const t_key key{entry, source_library, source_owner,
                transfer->m_source_pc, transfer->m_opcode, pc,
                target_library, target_owner,
                static_cast<uint32_t>(transfer->m_type),
                transfer->m_source_register, transfer->m_second_register,
                static_cast<uint32_t>(transfer->m_annulled_slot), reason, status};
            auto row = m_rows.find(key);
            if (row != m_rows.end())
            {
                ++row->second;
                ++m_classified;
            }
            else if (m_rows.size() < k_max_rows)
            {
                m_rows.emplace(key, 1u);
                ++m_classified;
            }
            else
            {
                ++m_overflow;
            }
        }
        else
        {
            ++m_unclassified;
        }
    }

    bool write(FILE* file, uint64_t first, uint64_t last, uint32_t stride) const
    {
        bool ok = file != nullptr;
        if (ok)
        {
            ok = std::fprintf(file,
                "ee_transfer_feedback_v1,%llu,%llu,%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%zu\n"
                "entry,source_library,source_owner,source_pc,opcode,destination,target_library,target_owner,type,rs,rt,annulled,reason,status,count\n",
                static_cast<unsigned long long>(first),
                static_cast<unsigned long long>(last), stride,
                static_cast<unsigned long long>(m_first_seen),
                static_cast<unsigned long long>(m_last_seen),
                static_cast<unsigned long long>(m_boundaries),
                static_cast<unsigned long long>(m_classified),
                static_cast<unsigned long long>(m_unclassified),
                static_cast<unsigned long long>(m_unverified),
                static_cast<unsigned long long>(m_overflow),
                static_cast<unsigned long long>(m_no_dispatch),
                static_cast<unsigned long long>(m_boundary_mismatch),
                static_cast<unsigned long long>(m_observation_gap), m_rows.size()) >= 0;
            for (const auto& [key, count] : m_rows)
            {
                const auto& [entry, library, owner, pc, opcode, target,
                    target_library, target_owner, type, rs, rt, annulled, reason, status] = key;
                if (std::fprintf(file,
                    "%08x,%u,%08x,%08x,%08x,%08x,%u,%08x,%u,%u,%u,%u,%u,%u,%llu\n",
                    entry, library, owner, pc, opcode, target, target_library,
                    target_owner, type, rs, rt, annulled, reason, status,
                    static_cast<unsigned long long>(count)) < 0)
                {
                    ok = false;
                    break;
                }
            }
            ok = ok && std::fflush(file) == 0 && std::ferror(file) == 0 &&
                m_overflow == 0u && m_classified != 0u;
        }
        return ok;
    }

private:
    using t_key = std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
        uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
        uint32_t, uint32_t>;
    c_ee_terminal_transfer_feedback m_classifier;
    std::map<t_key, uint64_t> m_rows;
    uint64_t m_first_seen = 0u;
    uint64_t m_last_seen = 0u;
    uint64_t m_no_dispatch = 0u;
    uint64_t m_boundary_mismatch = 0u;
    uint64_t m_observation_gap = 0u;
    uint64_t m_start = 0u;
    uint64_t m_last = 0u;
    uint64_t m_native_events = 0u;
    uint64_t m_boundaries = 0u;
    uint64_t m_classified = 0u;
    uint64_t m_unclassified = 0u;
    uint64_t m_unverified = 0u;
    uint64_t m_overflow = 0u;
    bool m_armed = false;
    bool m_observation_valid = false;
};

} // namespace ee
