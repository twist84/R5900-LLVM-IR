#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#ifdef EE_ENABLE_WEBGPU
namespace ee
{
class c_ee_webgpu_bridge;
class c_ee_gs_state;
class c_ee_gs_presentation_probe;
struct s_ee_gs_display_registers;
}
#endif

namespace ee::runner_detail
{
bool write_gs_ppm(
    const char* path, const std::vector<uint32_t>& pixels,
    uint32_t width, uint32_t height
);

#ifdef EE_ENABLE_WEBGPU
// Diagnostic-only, bounded field-start captures. An offscreen WebGPU
// replay uses the same guest scanout clock as a windowed one.
struct s_gs_field_probe
{
    FILE* m_file = nullptr;
    std::string m_prefix;
    uint64_t m_last_field = 0u;
    uint32_t m_captures = 0u;
    uint32_t m_start_dispatch = 0u;
    bool m_first_ppm[3]{};
    bool m_first_nonblack_ppm[3]{};
    uint64_t m_last_present_attempts = 0u;
    uint64_t m_last_present_succeeded = 0u;
};

bool capture_gs_field(
    s_gs_field_probe& probe, ee::c_ee_webgpu_bridge& gpu,
    const ee::c_ee_gs_state& gs,
    const ee::c_ee_gs_presentation_probe& presentation,
    const ee::s_ee_gs_display_registers& display, uint32_t crt_mode,
    uint64_t fields_started, uint64_t dispatches, uint64_t ee_cycle,
    uint32_t ee_pc);
#endif
} // namespace ee::runner_detail
