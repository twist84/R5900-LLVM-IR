#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

namespace ps2::gs::gpu
{
// CPU reference for the ordered, packed tile-list ABI consumed by raster().
// Keep first-touch tile order and ascending primitive order within each tile.
// A future GPU binning path must produce equivalent per-tile primitive lists.
class c_ordered_tile_bins
{
public:
    explicit c_ordered_tile_bins(std::uint32_t tiles_per_row)
    {
        reset_grid(tiles_per_row);
    }

    void reset_grid(std::uint32_t tiles_per_row)
    {
        m_tiles_per_row = tiles_per_row;
        m_count.assign(static_cast<std::size_t>(tiles_per_row) * tiles_per_row, 0u);
        m_fill.assign(m_count.size(), 0u);
        m_touched.clear();
        m_entries = 0u;
    }

    void begin()
    {
        for (const auto tile : m_touched)
        {
            m_count[tile] = 0u;
        }
        m_touched.clear();
        m_entries = 0u;
    }

    void count_span(int ty, int tx0, int tx1)
    {
        auto tile = static_cast<std::uint32_t>(ty) * m_tiles_per_row +
            static_cast<std::uint32_t>(tx0);
        for (int tx = tx0; tx <= tx1; ++tx, ++tile)
        {
            if (m_count[tile]++ == 0u)
            {
                m_touched.push_back(tile);
            }
        }
        m_entries += static_cast<std::uint32_t>(tx1 - tx0 + 1);
    }

    std::uint32_t tile_count() const
    {
        return static_cast<std::uint32_t>(m_touched.size());
    }

    std::uint32_t entry_count() const
    {
        return m_entries;
    }

    std::uint32_t header_words() const
    {
        return tile_count() * 2u + 2u;
    }

    std::uint32_t storage_words() const
    {
        return header_words() + (m_entries + 1u) / 2u;
    }

    // Header is (packed XY, first index) per tile, followed by a sentinel.
    // The caller then fills the packed uint16 primitive indices in draw order.
    void write_headers(std::uint32_t* words)
    {
        std::uint32_t cursor = 0u;
        for (std::uint32_t i = 0u; i < tile_count(); ++i)
        {
            const auto tile = m_touched[i];
            words[i * 2u] = (tile % m_tiles_per_row) |
                ((tile / m_tiles_per_row) << 16u);
            words[i * 2u + 1u] = cursor;
            m_fill[tile] = cursor;
            cursor += m_count[tile];
        }
        words[tile_count() * 2u] = 0u;
        words[tile_count() * 2u + 1u] = cursor;
        if (m_entries != 0u)
        {
            words[storage_words() - 1u] = 0u;
        }
    }

    void write_span(std::uint32_t* list, int ty, int tx0, int tx1,
        std::uint16_t primitive)
    {
        auto* bytes = reinterpret_cast<unsigned char*>(list);
        auto tile = static_cast<std::uint32_t>(ty) * m_tiles_per_row +
            static_cast<std::uint32_t>(tx0);
        for (int tx = tx0; tx <= tx1; ++tx, ++tile)
        {
            std::memcpy(bytes + 2u * m_fill[tile]++, &primitive, sizeof(primitive));
        }
    }

private:
    std::uint32_t m_tiles_per_row = 0u;
    std::uint32_t m_entries = 0u;
    std::vector<std::uint32_t> m_count;
    std::vector<std::uint32_t> m_fill;
    std::vector<std::uint32_t> m_touched;
};
}
