#pragma once

#include "mips/win32_window.h"

#include "ee_gs_display.h"
#include "ee_performance_overlay.h"
#include "ee_present_policy.h"

#include <cstdint>

namespace iop { class c_hw; }

namespace ee
{
class c_ee_webgpu_bridge;
class c_ee_gs_presentation_probe;

// raylib owns the window and host input; WebGPU owns GS rendering and swapchain.
class c_ee_raylib_window final
{
public:
    c_ee_raylib_window() = default;

    c_ee_raylib_window(const c_ee_raylib_window&) = delete;
    c_ee_raylib_window& operator=(const c_ee_raylib_window&) = delete;

    bool initialize();
    // Service host window messages while guest execution is suspended.
    void poll_compile_wait();
    void configure_presentation(uint32_t interval, bool adaptive)
    {
        m_present_policy.configure(interval, adaptive);
    }
    bool closed() const { return m_closed; }
    bool set_performance_report(std::FILE* report)
    {
        return m_performance_overlay.set_report(report);
    }
    void pump(c_ee_webgpu_bridge& bridge,
        const s_ee_gs_display_registers& registers,
        uint32_t crt_mode, uint64_t field_count,
        c_ee_gs_presentation_probe* probe, iop::c_hw* iop_hardware,
        const s_ee_performance_counters& counters, bool behind = false);
    bool consume_pc_profile_toggle();

private:
    c_ee_performance_overlay m_performance_overlay{};
    uint64_t m_presentations = 0u;
    bool m_ready = false;
    bool m_closed = false;
    bool m_gpu_profile_enabled = false;
    bool m_pc_profile_toggle_requested = false;
    uint64_t m_last_fields = 0u;
    double m_last_host_poll = 0.0;
    c_ee_present_policy m_present_policy;
    const char* m_present_aspect = nullptr;
    int m_present_width = 0;
    int m_present_height = 0;
    int m_present_source_width = 0;
    int m_present_source_height = 0;
    uint32_t m_present_crt = 0u;
    uint64_t m_present_smode2 = 0u;
    bool m_present_failed = false;
    int m_display_width = 0;
    int m_display_height = 0;
    mips::c_win32_window m_window;
};
}
