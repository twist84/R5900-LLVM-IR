#pragma once

#include "ee_vu1.h"

#include <filesystem>
#include <fstream>
#include <limits>
#include <type_traits>

namespace ee
{
// Full launch-boundary state. Pending interpreter pipelines are local to
// s_ee_vu1_execution and are freshly created for these synchronous launches.
// This format does not describe mid-slice or direct asynchronous execution.
struct s_vu1_replay_record
{
    uint32_t m_abi = 0u;
    uint32_t m_pc = 0u;
    uint32_t m_top = 0u;
    uint32_t m_itop = 0u;
    uint64_t m_code_hash = 0u;
    uint64_t m_ordinal = 0u;
    std::array<uint8_t, c_ee_vu1::k_memory_size> m_code{};
    s_ee_vu1_state m_before{}, m_after{};
    std::array<uint8_t, c_ee_vu1::k_memory_size> m_data_before{}, m_data_after{};
    std::vector<uint8_t> m_path_before, m_path_after;
    std::vector<uint32_t> m_kicks;
    s_ee_vu1_issue m_issue{};
    bool m_accepted = false;
};

// Explicit little-endian fields, no padding, pointers, or host layout.
class c_vu1_replay_codec
{
public:
    static constexpr uint32_t k_version = 1u;
    static constexpr uint32_t k_max_path = 16u * 1024u * 1024u;

    static bool write(const std::filesystem::path& path, s_vu1_replay_record& record)
    {
        if (std::filesystem::exists(path))
        {
            return false;
        }
        std::ofstream stream(path, std::ios::binary | std::ios::out);
        c_vu1_replay_codec codec(nullptr, &stream);
        const bool ok = codec.record(record);
        stream.close();
        return ok && bool(stream);
    }

    static bool read(const std::filesystem::path& path, s_vu1_replay_record& record)
    {
        std::ifstream stream(path, std::ios::binary | std::ios::in);
        c_vu1_replay_codec codec(&stream, nullptr);
        return codec.record(record) && stream.peek() == std::char_traits<char>::eof() && !stream.bad();
    }

    static bool same_state(const s_ee_vu1_state& x, const s_ee_vu1_state& y)
    {
        return x.m_vf == y.m_vf && x.m_vi == y.m_vi && x.m_acc == y.m_acc &&
            x.m_i == y.m_i && x.m_q == y.m_q && x.m_p == y.m_p && x.m_r == y.m_r &&
            x.m_mac == y.m_mac && x.m_status == y.m_status && x.m_clip == y.m_clip &&
            x.m_tpc == y.m_tpc && x.m_initialized == y.m_initialized &&
            x.m_acc_overflow_mask == y.m_acc_overflow_mask;
    }

    static bool same_issue(const s_ee_vu1_issue& x, const s_ee_vu1_issue& y)
    {
        return x.m_pc == y.m_pc && x.m_lower == y.m_lower && x.m_upper == y.m_upper &&
            x.m_steps == y.m_steps && x.m_cycles == y.m_cycles &&
            x.m_kick_reject == y.m_kick_reject && x.m_kick_address == y.m_kick_address &&
            x.m_kick_tag_address == y.m_kick_tag_address &&
            x.m_kick_packet_qwc == y.m_kick_packet_qwc &&
            x.m_kick_staged_qwc == y.m_kick_staged_qwc && x.m_kick_tag == y.m_kick_tag;
    }

    static bool same_input(const s_vu1_replay_record& x, const s_vu1_replay_record& y)
    {
        return x.m_pc == y.m_pc && x.m_code_hash == y.m_code_hash &&
            x.m_top == y.m_top && x.m_itop == y.m_itop && x.m_code == y.m_code &&
            x.m_data_before == y.m_data_before && x.m_path_before == y.m_path_before &&
            same_state(x.m_before, y.m_before);
    }

private:
    c_vu1_replay_codec(std::istream* input, std::ostream* output)
        : m_input(input), m_output(output)
    {
    }

    template<typename T>
    bool integer(T& value)
    {
        static_assert(std::is_unsigned_v<T>);
        if (m_input != nullptr)
        {
            uint64_t bits = 0u;
            for (size_t i = 0u; i < sizeof(T); ++i)
            {
                const auto ch = m_input->get();
                if (ch == std::char_traits<char>::eof())
                {
                    return false;
                }
                bits |= static_cast<uint64_t>(static_cast<uint8_t>(ch)) << (i * 8u);
            }
            value = static_cast<T>(bits);
            return true;
        }
        for (size_t i = 0u; i < sizeof(T); ++i)
        {
            m_output->put(static_cast<char>((static_cast<uint64_t>(value) >> (i * 8u)) & 0xffu));
        }
        return bool(*m_output);
    }

    bool bytes(uint8_t* data, size_t size)
    {
        if (size == 0u)
        {
            return true;
        }
        const auto count = static_cast<std::streamsize>(size);
        if (m_input != nullptr)
        {
            m_input->read(reinterpret_cast<char*>(data), count);
            return bool(*m_input);
        }
        m_output->write(reinterpret_cast<const char*>(data), count);
        return bool(*m_output);
    }

    bool path_bytes(std::vector<uint8_t>& path)
    {
        if (path.size() > k_max_path)
        {
            return false;
        }
        uint32_t size = static_cast<uint32_t>(path.size());
        if (!integer(size) || size > k_max_path)
        {
            return false;
        }
        if (m_input != nullptr)
        {
            path.resize(size);
        }
        return bytes(path.data(), path.size());
    }

    bool state(s_ee_vu1_state& value)
    {
        for (auto& vector : value.m_vf)
        {
            for (auto& lane : vector)
            {
                if (!integer(lane))
                {
                    return false;
                }
            }
        }
        for (auto& reg : value.m_vi)
        {
            if (!integer(reg))
            {
                return false;
            }
        }
        for (auto& lane : value.m_acc)
        {
            if (!integer(lane))
            {
                return false;
            }
        }
        uint32_t initialized = value.m_initialized ? 1u : 0u;
        const bool ok = integer(value.m_i) && integer(value.m_q) &&
            integer(value.m_p) && integer(value.m_r) && integer(value.m_mac) &&
            integer(value.m_status) && integer(value.m_clip) && integer(value.m_tpc) &&
            integer(value.m_acc_overflow_mask) && integer(initialized) && initialized <= 1u;
        value.m_initialized = initialized != 0u;
        return ok;
    }

    bool issue(s_ee_vu1_issue& value)
    {
        auto reject = static_cast<uint32_t>(value.m_kick_reject);
        const bool ok = integer(value.m_pc) && integer(value.m_lower) && integer(value.m_upper) &&
            integer(value.m_steps) && integer(value.m_cycles) && integer(reject) &&
            reject <= static_cast<uint32_t>(e_ee_vu1_kick_reject::batch_qwc_limit) &&
            integer(value.m_kick_address) && integer(value.m_kick_tag_address) &&
            integer(value.m_kick_packet_qwc) && integer(value.m_kick_staged_qwc) &&
            integer(value.m_kick_tag);
        value.m_kick_reject = static_cast<e_ee_vu1_kick_reject>(reject);
        return ok;
    }

    bool kicks(std::vector<uint32_t>& addresses)
    {
        if (addresses.size() > c_ee_vu1::k_max_steps)
        {
            return false;
        }
        uint32_t size = static_cast<uint32_t>(addresses.size());
        if (!integer(size) || size > c_ee_vu1::k_max_steps)
        {
            return false;
        }
        if (m_input != nullptr)
        {
            addresses.resize(size);
        }
        for (auto& address : addresses)
        {
            if (!integer(address))
            {
                return false;
            }
        }
        return true;
    }

    bool record(s_vu1_replay_record& value)
    {
        uint32_t magic = 0x31525556u; // VUR1
        uint32_t version = k_version;
        uint32_t accepted = value.m_accepted ? 1u : 0u;
        const bool ok = integer(magic) && magic == 0x31525556u &&
            integer(version) && version == k_version && integer(value.m_abi) &&
            integer(value.m_pc) && value.m_pc < c_ee_vu1::k_memory_size &&
            (value.m_pc & 7u) == 0u && integer(value.m_top) && integer(value.m_itop) &&
            integer(value.m_code_hash) && value.m_code_hash != 0u &&
            integer(value.m_ordinal) && value.m_ordinal != 0u &&
            bytes(value.m_code.data(), value.m_code.size()) &&
            state(value.m_before) && bytes(value.m_data_before.data(), value.m_data_before.size()) &&
            path_bytes(value.m_path_before) && state(value.m_after) &&
            bytes(value.m_data_after.data(), value.m_data_after.size()) &&
            path_bytes(value.m_path_after) && kicks(value.m_kicks) &&
            issue(value.m_issue) && integer(accepted) && accepted <= 1u;
        value.m_accepted = accepted != 0u;
        return ok;
    }

    std::istream* m_input;
    std::ostream* m_output;
};
} // namespace ee
