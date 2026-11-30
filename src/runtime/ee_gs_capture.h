#pragma once

#include "ee_gif.h"
#include "ee_gs_display.h"

#include <array>
#include <cstdio>
#include <cstdint>
#include <vector>

namespace ee
{
// Native diagnostic stream, not a PCSX2 GS dump or a save state.
// Starts at bridge initialization; all scalar fields are little-endian.
// Explicit terminator distinguishes a completed capture from truncation.
enum class e_gs_capture_record : uint32_t
{
    end = 0u,
    batch = 1u,
    scanout = 2u,
    read_vram = 3u,
    read_clut = 4u,
    display_readback = 5u,
    frame_readback = 6u
};

namespace gs_capture
{
inline constexpr std::array<uint8_t, 8> k_magic{'G','S','C','A','P',1,0,0};
inline constexpr uint32_t k_max_events = 1u << 20u;
inline constexpr uint32_t k_max_qwc = 1u << 20u;
inline constexpr uint64_t k_max_capture_bytes = 256ull * 1024u * 1024u;

inline bool write_scalar(FILE* file, uint64_t value, size_t bytes)
{
    uint8_t data[8]{};
    for (size_t i = 0u; i < bytes; ++i)
    {
        data[i] = static_cast<uint8_t>(value >> (i * 8u));
    }
    return std::fwrite(data, 1u, bytes, file) == bytes;
}

inline bool read_scalar(FILE* file, uint64_t& value, size_t bytes)
{
    uint8_t data[8]{};
    if (std::fread(data, 1u, bytes, file) != bytes)
    {
        return false;
    }
    value = 0u;
    for (size_t i = 0u; i < bytes; ++i)
    {
        value |= static_cast<uint64_t>(data[i]) << (i * 8u);
    }
    return true;
}

inline bool valid_event(const s_ee_gif_event& event, uint32_t qwc)
{
    const uint64_t bytes = static_cast<uint64_t>(qwc) * 16u;
    return static_cast<uint32_t>(event.m_type) <=
        static_cast<uint32_t>(e_ee_gif_event_type::image) &&
        (event.m_type != e_ee_gif_event_type::image ||
         (event.m_byte_offset <= bytes &&
          static_cast<uint64_t>(event.m_qwc) * 16u <= bytes - event.m_byte_offset));
}
}

class c_ee_gs_capture_writer
{
public:
    c_ee_gs_capture_writer() = default;
    c_ee_gs_capture_writer(const c_ee_gs_capture_writer&) = delete;
    c_ee_gs_capture_writer& operator=(const c_ee_gs_capture_writer&) = delete;

    ~c_ee_gs_capture_writer()
    {
        if (m_file != nullptr)
        {
            finish();
            if (m_owned)
            {
                std::fclose(m_file);
            }
        }
    }

    bool begin(FILE* file)
    {
        if (m_file != nullptr || file == nullptr)
        {
            return false;
        }
        m_file = file;
        m_bytes = gs_capture::k_magic.size();
        m_good = std::fwrite(gs_capture::k_magic.data(), 1u,
            gs_capture::k_magic.size(), file) == gs_capture::k_magic.size();
        return m_good;
    }

    bool open(const char* path)
    {
        if (m_file != nullptr)
        {
            return false;
        }
        FILE* file = std::fopen(path, "wbx"); // Never overwrite a previous capture.
        if (file == nullptr)
        {
            return false;
        }
        m_owned = true;
        return begin(file);
    }

    bool active() const
    {
        return m_good && !m_finished;
    }

    bool batch(const s_ee_gif_event* events, size_t count,
        const uint8_t* data, uint32_t qwc)
    {
        if (count > gs_capture::k_max_events || qwc > gs_capture::k_max_qwc ||
            (count != 0u && events == nullptr) || (qwc != 0u && data == nullptr))
        {
            m_good = false;
            return false;
        }
        for (size_t i = 0u; i < count; ++i)
        {
            if (!gs_capture::valid_event(events[i], qwc))
            {
                m_good = false;
                return false;
            }
        }
        const auto payload = static_cast<uint64_t>(qwc) * 16u;
        if (!reserve(12u + static_cast<uint64_t>(count) * 32u + payload) ||
            !put(static_cast<uint32_t>(e_gs_capture_record::batch), 4u) ||
            !put(count, 4u) || !put(qwc, 4u))
        {
            return false;
        }
        for (size_t i = 0u; i < count; ++i)
        {
            const auto& e = events[i];
            if (!put(static_cast<uint32_t>(e.m_type), 4u) ||
                !put(e.m_register, 4u) || !put(e.m_byte_offset, 4u) ||
                !put(e.m_qwc, 4u) || !put(e.m_word0, 8u) || !put(e.m_word1, 8u))
            {
                return false;
            }
        }
        if (payload != 0u)
        {
            m_good = std::fwrite(data, 1u, static_cast<size_t>(payload), m_file) == payload;
        }
        return m_good;
    }

    bool boundary(e_gs_capture_record type, uint64_t argument = 0u)
    {
        return reserve(12u) && put(static_cast<uint32_t>(type), 4u) && put(argument, 8u);
    }

    bool display(e_gs_capture_record type, const s_ee_gs_display_registers& regs,
        uint32_t crt_mode, uint64_t argument)
    {
        if (!reserve(72u) || !put(static_cast<uint32_t>(type), 4u) ||
            !put(crt_mode, 4u) || !put(argument, 8u))
        {
            return false;
        }
        for (uint32_t i = 0u; i < 7u; ++i)
        {
            if (!put(regs.register_value(i), 8u))
            {
                return false;
            }
        }
        return true;
    }

    bool finish()
    {
        if (!m_finished)
        {
            m_good = active() && put(static_cast<uint32_t>(e_gs_capture_record::end), 4u) &&
                std::fflush(m_file) == 0;
            m_finished = true;
        }
        return m_good;
    }

private:
    bool reserve(uint64_t bytes)
    {
        m_good = active() && bytes <= gs_capture::k_max_capture_bytes - m_bytes - 4u;
        if (m_good)
        {
            m_bytes += bytes;
        }
        return m_good;
    }

    bool put(uint64_t value, size_t bytes)
    {
        m_good = m_good && gs_capture::write_scalar(m_file, value, bytes);
        return m_good;
    }

    FILE* m_file = nullptr;
    uint64_t m_bytes = 0u;
    bool m_owned = false;
    bool m_good = false;
    bool m_finished = false;
};

struct s_ee_gs_capture_record
{
    e_gs_capture_record m_type = e_gs_capture_record::end;
    std::vector<s_ee_gif_event> m_events;
    std::vector<uint8_t> m_data;
    uint32_t m_qwc = 0u;
    s_ee_gs_display_registers m_display{};
    uint32_t m_crt_mode = 0u;
    uint64_t m_argument = 0u;
};

class c_ee_gs_capture_reader
{
public:
    bool begin(FILE* file)
    {
        std::array<uint8_t, 8> magic{};
        m_file = file;
        m_finished = false;
        m_bytes = magic.size();
        m_good = file != nullptr && std::fread(magic.data(), 1u, magic.size(), file) ==
            magic.size() && magic == gs_capture::k_magic;
        return m_good;
    }

    bool next(s_ee_gs_capture_record& out)
    {
        uint64_t type = 0u;
        if (!get(type, 4u) || type > static_cast<uint32_t>(e_gs_capture_record::frame_readback))
        {
            return fail();
        }
        out = {};
        out.m_type = static_cast<e_gs_capture_record>(type);
        switch (out.m_type)
        {
        case e_gs_capture_record::end:
            m_finished = true;
            return std::fgetc(m_file) == EOF && !std::ferror(m_file) ? true : fail();
        case e_gs_capture_record::batch:
            return read_batch(out);
        case e_gs_capture_record::read_vram:
        case e_gs_capture_record::read_clut:
            return get(out.m_argument, 8u);
        case e_gs_capture_record::scanout:
        case e_gs_capture_record::display_readback:
        case e_gs_capture_record::frame_readback:
        {
            uint64_t mode = 0u;
            if (!get(mode, 4u) || !get(out.m_argument, 8u))
            {
                return fail();
            }
            out.m_crt_mode = static_cast<uint32_t>(mode);
            for (uint32_t i = 0u; i < 7u; ++i)
            {
                uint64_t value = 0u;
                if (!get(value, 8u))
                {
                    return fail();
                }
                out.m_display.set_register(i, value);
            }
            return true;
        }
        }
        return fail();
    }

private:
    bool fail()
    {
        m_good = false;
        return false;
    }

    bool get(uint64_t& value, size_t bytes)
    {
        if (!m_good || m_finished || bytes > gs_capture::k_max_capture_bytes - m_bytes ||
            !gs_capture::read_scalar(m_file, value, bytes))
        {
            return fail();
        }
        m_bytes += bytes;
        return true;
    }

    bool read_batch(s_ee_gs_capture_record& out)
    {
        uint64_t count = 0u, qwc = 0u;
        if (!get(count, 4u) || !get(qwc, 4u) ||
            count > gs_capture::k_max_events || qwc > gs_capture::k_max_qwc ||
            count * 32u + qwc * 16u > gs_capture::k_max_capture_bytes - m_bytes)
        {
            return fail();
        }
        out.m_qwc = static_cast<uint32_t>(qwc);
        out.m_events.resize(static_cast<size_t>(count));
        for (auto& e : out.m_events)
        {
            uint64_t type = 0u, reg = 0u, offset = 0u, words = 0u;
            if (!get(type, 4u) || type > static_cast<uint32_t>(e_ee_gif_event_type::image) ||
                !get(reg, 4u) || !get(offset, 4u) || !get(words, 4u) ||
                !get(e.m_word0, 8u) || !get(e.m_word1, 8u))
            {
                return fail();
            }
            e.m_type = static_cast<e_ee_gif_event_type>(type);
            e.m_register = static_cast<uint32_t>(reg);
            e.m_byte_offset = static_cast<uint32_t>(offset);
            e.m_qwc = static_cast<uint32_t>(words);
            if (!gs_capture::valid_event(e, out.m_qwc))
            {
                return fail();
            }
        }
        out.m_data.resize(static_cast<size_t>(qwc) * 16u);
        if (!out.m_data.empty() && std::fread(out.m_data.data(), 1u, out.m_data.size(),
            m_file) != out.m_data.size())
        {
            return fail();
        }
        m_bytes += out.m_data.size();
        return true;
    }

    FILE* m_file = nullptr;
    uint64_t m_bytes = 0u;
    bool m_good = false;
    bool m_finished = false;
};
}
