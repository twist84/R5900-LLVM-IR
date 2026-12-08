#pragma once

namespace ee
{
class ee_memory;
class elf_loader;
}

namespace ee::runner_detail
{
bool load_kernel_ram_snapshot(const char* path, ee::ee_memory* memory);
bool load_segments(
    const ee::elf_loader& image,
    ee::ee_memory* memory
);
} // namespace ee::runner_detail
