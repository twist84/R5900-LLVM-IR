#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace llvm::module_builder_detail
{
inline std::string u32hex(uint32_t v)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%x", v);
    return buf;
}
} // namespace llvm::module_builder_detail
