#include "elf_loader.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace
{
using t_image = std::array<uint8_t, 1024>;
constexpr uint32_t text_address = 0x00100000u;
constexpr uint32_t section_offset = 0x200u;
constexpr uint32_t string_offset = 0x160u;
constexpr uint32_t symbol_offset = 0x180u;

void put16(t_image& bytes, size_t offset, uint16_t value)
{
    for (unsigned index = 0; index < 2; ++index)
    {
        bytes[offset + index] = static_cast<uint8_t>(value >> (index * 8u));
    }
}

void put32(t_image& bytes, size_t offset, uint32_t value)
{
    for (unsigned index = 0; index < 4; ++index)
    {
        bytes[offset + index] = static_cast<uint8_t>(value >> (index * 8u));
    }
}

t_image make_image(uint16_t type, uint16_t section_stride,
    uint32_t symbol_stride, uint32_t symbol_type)
{
    t_image bytes{};
    bytes[0] = 0x7f;
    bytes[1] = 'E';
    bytes[2] = 'L';
    bytes[3] = 'F';
    bytes[4] = 1;
    bytes[5] = 1;
    bytes[6] = 1;
    put16(bytes, 16, type);
    put16(bytes, 18, 8);
    put32(bytes, 20, 1);
    put32(bytes, 24, text_address);
    put32(bytes, 28, 52);
    put32(bytes, 32, section_offset);
    put16(bytes, 40, 52);
    put16(bytes, 42, 32);
    put16(bytes, 44, 1);
    put16(bytes, 46, section_stride);
    put16(bytes, 48, 4);
    put32(bytes, 52, 1);
    put32(bytes, 56, 0x100);
    put32(bytes, 60, text_address);
    put32(bytes, 64, text_address);
    put32(bytes, 68, 16);
    put32(bytes, 72, 16);
    put32(bytes, 76, 5);
    put32(bytes, 80, 4);
    constexpr std::array<uint8_t, 15> names{
        0, 's', 't', 'a', 'r', 't', 0, 'o', 'b', 'j', 0, 'e', 'x', 't', 0
    };
    std::copy(names.begin(), names.end(), bytes.begin() + string_offset);
    const auto section = [&](size_t index, uint32_t section_type,
        uint32_t offset, uint32_t size, uint32_t link, uint32_t stride)
    {
        const auto at = section_offset + index * section_stride;
        put32(bytes, at + 4, section_type);
        put32(bytes, at + 16, offset);
        put32(bytes, at + 20, size);
        put32(bytes, at + 24, link);
        put32(bytes, at + 32, 4);
        put32(bytes, at + 36, stride);
    };
    section(1, 1, 0x100, 16, 0, 0);
    put32(bytes, section_offset + section_stride + 12, text_address);
    section(2, 3, string_offset, static_cast<uint32_t>(names.size()), 0, 0);
    section(3, symbol_type, symbol_offset, 4 * symbol_stride, 2, symbol_stride);
    const auto symbol = [&](size_t index, uint32_t name, uint32_t value,
        uint8_t info, uint16_t shndx)
    {
        const auto at = symbol_offset + index * symbol_stride;
        put32(bytes, at, name);
        put32(bytes, at + 4, value);
        put32(bytes, at + 8, shndx == 0 ? 0u : 4u);
        bytes[at + 12] = info;
        put16(bytes, at + 14, shndx);
    };
    symbol(1, 1, text_address, 0x12, 1);
    symbol(2, 7, text_address + 4, 0x11, 1);
    symbol(3, 11, 0, 0x12, 0);
    return bytes;
}

bool check_case(uint16_t type, uint16_t section_stride,
    uint32_t symbol_stride, uint32_t symbol_type)
{
    const auto bytes = make_image(type, section_stride, symbol_stride, symbol_type);
    ee::elf_loader loader;
    bool passed = loader.load_buffer(bytes.data(), bytes.size()) &&
        loader.entry_point() == text_address && loader.machine() == 8 &&
        loader.segments().size() == 1 && loader.symbols().size() == 4;
    if (passed)
    {
        const auto& symbols = loader.symbols();
        const auto& null_symbol = symbols[0];
        const auto& function = symbols[1];
        const auto& object = symbols[2];
        const auto& external = symbols[3];
        passed = null_symbol.name.empty() && null_symbol.value == 0 &&
            null_symbol.size == 0 && null_symbol.is_undefined && !null_symbol.is_function &&
            function.name == "start" && function.value == text_address &&
            function.size == 4 && function.is_function && !function.is_undefined &&
            object.name == "obj" && object.value == text_address + 4 &&
            object.size == 4 && !object.is_function && !object.is_undefined &&
            external.name == "ext" && external.value == 0 && external.size == 0 &&
            external.is_function && external.is_undefined &&
            loader.find_symbol(text_address) == &function &&
            loader.find_symbol(text_address + 4) == &object &&
            loader.find_function_at(text_address + 4) == &function &&
            loader.find_symbol(0) == nullptr;
    }
    std::printf("ELF type=%u section_stride=%u symbol_stride=%u symbol_type=%u %s\n",
        static_cast<unsigned>(type), static_cast<unsigned>(section_stride),
        static_cast<unsigned>(symbol_stride), static_cast<unsigned>(symbol_type),
        passed ? "PASS" : "FAIL");
    return passed;
}
}

int main()
{
    unsigned cases = 0;
    unsigned failures = 0;
    for (const auto type : {uint16_t{1}, uint16_t{2}})
    {
        for (const auto section_stride : {uint16_t{40}, uint16_t{48}})
        {
            for (const auto symbol_stride : {16u, 20u})
            {
                for (const auto symbol_type : {2u, 11u})
                {
                    ++cases;
                    failures += check_case(type, section_stride, symbol_stride, symbol_type) ? 0u : 1u;
                }
            }
        }
    }
    std::printf("ELF symbol stride cases=%u failures=%u\n", cases, failures);
    return failures == 0 ? 0 : 1;
}
