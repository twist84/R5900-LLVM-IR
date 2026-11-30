#pragma once

#include "../gs.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace ps2::gs::gpu
{
// Physical VRAM blocks (256 bytes each), grouped by 8 KiB physical page.
// Every bit is an entire block: distinct pixels sharing a block are
// conservatively considered dependent, including mixed pixel formats.
class c_vram_block_mask
{
public:
    static constexpr std::uint32_t k_blocks = kMemorySize / 256u;
    static constexpr std::uint32_t k_pages = k_blocks / 32u;

    void clear()
    {
        m_pages.fill(0u);
    }

    void fill()
    {
        m_pages.fill(0xffffffffu);
    }

    void set(std::uint32_t block)
    {
        block &= k_blocks - 1u;
        m_pages[block / 32u] |= 1u << (block % 32u);
    }

    void merge(const c_vram_block_mask& other)
    {
        for (std::uint32_t page = 0u; page < k_pages; ++page)
        {
            m_pages[page] |= other.m_pages[page];
        }
    }

    // Include the complete nominal image for the optional decode pass.
    // Region repeat can address MIN | MAX, not just MAX.
    static constexpr std::uint32_t texture_axis_max(std::uint32_t size_log2,
        std::uint32_t mode, std::uint32_t limits)
    {
        const auto nominal = (1u << size_log2) - 1u;
        const auto mn = limits & 0x3ffu;
        const auto mx = (limits >> 16u) & 0x3ffu;
        return mode == 3u ? std::max(nominal, mn | mx) :
            mode == 2u ? std::max(nominal, std::max(mn, mx)) : nominal;
    }

    bool contains(std::uint32_t block) const
    {
        block &= k_blocks - 1u;
        return (m_pages[block / 32u] & (1u << (block % 32u))) != 0u;
    }

    bool intersects(const c_vram_block_mask& other) const
    {
        for (std::uint32_t page = 0u; page < k_pages; ++page)
        {
            if ((m_pages[page] & other.m_pages[page]) != 0u)
            {
                return true;
            }
        }
        return false;
    }

    // Upload shader masks x/y to 11 bits before addressing VRAM.
    // Walk the logical swizzle blocks touched by the rectangle, including
    // coordinate wrap, non-page-aligned base pointers and VRAM wrap.
    // The LUT is the same byte/nibble offset table uploaded to the shader.
    bool add_upload_rect(const std::vector<std::uint32_t>& tables,
        std::uint32_t bp, std::uint32_t bw, std::uint32_t psm,
        std::uint32_t x0, std::uint32_t y0, std::uint32_t x1, std::uint32_t y1)
    {
        if (x0 > x1 || y0 > y1 || tables.size() < 45056u)
        {
            return false;
        }
        std::uint32_t pw = 64u, ph = 32u, block_w = 8u, block_h = 8u;
        std::uint32_t table = 0u, nibble = 0u;
        switch (psm)
        {
        case PSMCT32: case PSMCT24: case PSMT8H: case PSMT4HL: case PSMT4HH:
            break;
        case PSMZ32: case PSMZ24:
            table = 2048u;
            break;
        case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S:
            ph = 64u;
            block_w = 16u;
            switch (psm)
            {
            case PSMCT16: table = 4096u; break;
            case PSMCT16S: table = 8192u; break;
            case PSMZ16: table = 12288u; break;
            default: table = 16384u; break;
            }
            break;
        case PSMT8:
            pw = 128u;
            ph = 64u;
            block_w = block_h = 16u;
            table = 20480u;
            break;
        case PSMT4:
            pw = ph = 128u;
            block_w = 32u;
            block_h = 16u;
            table = 28672u;
            nibble = 1u;
            break;
        default:
            return false;
        }

        const auto per_row = std::max(1u, bw * 64u / pw);
        // A complete coordinate period covers all possible positions.
        // Use 64-bit endpoints to avoid overflow before applying the wrap.
        const auto width = std::min<std::uint64_t>(
            static_cast<std::uint64_t>(x1) - x0 + 1u, 2048u);
        const auto height = std::min<std::uint64_t>(
            static_cast<std::uint64_t>(y1) - y0 + 1u, 2048u);
        const auto x_start = x0 & 2047u;
        const auto y_start = y0 & 2047u;
        const auto x_end = x_start + static_cast<std::uint32_t>(width) - 1u;
        const auto y_end = y_start + static_cast<std::uint32_t>(height) - 1u;
        for (auto row = y_start / block_h; row <= y_end / block_h; ++row)
        {
            const auto y = (row * block_h) & 2047u;
            for (auto col = x_start / block_w; col <= x_end / block_w; ++col)
            {
                const auto x = (col * block_w) & 2047u;
                const auto page = x / pw + y / ph * per_row;
                const auto offset = tables[table + (y % ph) * pw + x % pw];
                const auto block = (bp + page * 32u + ((offset >> nibble) / 256u)) &
                    (k_blocks - 1u);
                m_pages[block / 32u] |= 1u << (block % 32u);
            }
        }
        return true;
    }

private:
    std::array<std::uint32_t, k_pages> m_pages{};
};
}
