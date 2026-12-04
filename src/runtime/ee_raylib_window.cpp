#include "ee_raylib_window.h"

#include "iop_hw.h"

#include "ee_webgpu_bridge.h"
#include "ee_gs_presentation_probe.h"
#include "ee_runtime_profile.h"
#include "ps2_webgpu/gs/gpu/gpu.hpp"
#include "ps2_webgpu/gs/gpu/native_viewport.hpp"

#include <raylib.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <numeric>

namespace ee
{
namespace
{
mips::s_framebuffer_size fit_window(int width, int height, int ratio_width, int ratio_height)
{
    const auto viewport = ps2::gs::gpu::window_viewport(width, height,
        ratio_width, ratio_height, "native");
    return {viewport.width, viewport.height};
}

void poll_controller(iop::c_hw& hardware)
{
    int pad = 0;
    for (; pad < 4 && !IsGamepadAvailable(pad); ++pad)
    {
    }
    if (pad == 4)
    {
        hardware.set_sio2_pad0_input(0u, 128u, 128u, 128u, 128u);
        return;
    }

    constexpr int pad_buttons[] = {
        GAMEPAD_BUTTON_MIDDLE_LEFT, GAMEPAD_BUTTON_LEFT_THUMB,
        GAMEPAD_BUTTON_RIGHT_THUMB, GAMEPAD_BUTTON_MIDDLE_RIGHT,
        GAMEPAD_BUTTON_LEFT_FACE_UP, GAMEPAD_BUTTON_LEFT_FACE_RIGHT,
        GAMEPAD_BUTTON_LEFT_FACE_DOWN, GAMEPAD_BUTTON_LEFT_FACE_LEFT,
        GAMEPAD_BUTTON_LEFT_TRIGGER_2, GAMEPAD_BUTTON_RIGHT_TRIGGER_2,
        GAMEPAD_BUTTON_LEFT_TRIGGER_1, GAMEPAD_BUTTON_RIGHT_TRIGGER_1,
        GAMEPAD_BUTTON_RIGHT_FACE_UP, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT,
        GAMEPAD_BUTTON_RIGHT_FACE_DOWN, GAMEPAD_BUTTON_RIGHT_FACE_LEFT
    };
    uint16_t buttons = 0u;
    for (uint32_t bit = 0u; bit < 16u; ++bit)
    {
        if (IsGamepadButtonDown(pad, pad_buttons[bit]))
        {
            buttons |= static_cast<uint16_t>(1u << bit);
        }
    }

    const auto axis = [pad](int index)
    {
        const float position = std::clamp(
            GetGamepadAxisMovement(pad, index), -1.0f, 1.0f);
        if (std::abs(position) <= 0.12f)
        {
            return uint8_t{128u};
        }
        return static_cast<uint8_t>(std::lround((position + 1.0f) * 127.5f));
    };
    hardware.set_sio2_pad0_input(buttons,
        axis(GAMEPAD_AXIS_RIGHT_X), axis(GAMEPAD_AXIS_RIGHT_Y),
        axis(GAMEPAD_AXIS_LEFT_X), axis(GAMEPAD_AXIS_LEFT_Y));
}
}

bool c_ee_raylib_window::initialize()
{
    if (m_ready)
    {
        return true;
    }

    constexpr int initial_height = 720;
    const auto ratio = ps2::gs::gpu::display_ratio(0, 0,
        ps2::gs::gpu::current_display_aspect(true));
    const int initial_width = ps2::gs::gpu::aspect_width(initial_height, ratio);
    m_window.set_display_aspect(ratio.width, ratio.height, &fit_window);
    if (!m_window.open(initial_width, initial_height, "PlayStation 2 - native WebGPU",
            std::getenv("PS2_GS_PARENT_HWND")))
    {
        return false;
    }

    const auto surface = m_window.surface();
    ps2::gs::gpu::SurfaceTarget target{};
    target.kind = ps2::gs::gpu::SurfaceTarget::Win32;
    target.display = surface.m_instance_handle;
    target.surface = surface.m_window_handle;
    target.width = static_cast<uint32_t>(surface.m_width);
    target.height = static_cast<uint32_t>(surface.m_height);
    if (target.display == nullptr || !ps2::gs::gpu::attach_surface(target))
    {
        std::fprintf(stderr, "raylib: WebGPU surface creation failed\n");
        m_window.close();
        return false;
    }

    m_ready = true;
    m_closed = false;
    m_last_host_poll = GetTime();
    std::printf(
        "GS WebGPU window: raylib HWND, wgpu-native DX12 surface%s\n",
        m_window.embedded() ? " (embedded in launcher)" : "");
    return true;
}

void c_ee_raylib_window::poll_compile_wait()
{
    if (m_ready && !m_closed)
    {
        // Do not resize/present, service GS/IOP or sample guest input here.
        // The normal pump handles close and presentation after resumption.
        m_window.poll_events();
    }
}

void c_ee_raylib_window::pump(c_ee_webgpu_bridge& bridge,
    const s_ee_gs_display_registers& registers,
    uint32_t crt_mode, uint64_t field_count,
    c_ee_gs_presentation_probe* probe, iop::c_hw* iop_hardware,
    const s_ee_performance_counters& counters, bool behind)
{
    if (!m_ready || m_closed)
    {
        return;
    }

    // Host time only controls event polling; guest scanout drives frames.
    const double now = GetTime();
    const bool advanced = field_count != m_last_fields;
    if (!advanced && now - m_last_host_poll < 1.0 / 120.0)
    {
        return;
    }

    m_last_host_poll = now;
    // Decode the same active display circuit as the renderer, without
    // submitting GPU work or changing guest state. Retain the last valid
    // native dimensions when the GS temporarily disables scanout.
    const char* aspect = ps2::gs::gpu::current_display_aspect();
    if (advanced)
    {
        (void)c_ee_webgpu_bridge::display_dimensions(registers, crt_mode,
            m_display_width, m_display_height);
    }
    const auto ratio = ps2::gs::gpu::display_ratio(m_display_width, m_display_height, aspect);
    const int divisor = std::gcd(ratio.width, ratio.height);
    m_window.set_display_aspect(ratio.width / divisor, ratio.height / divisor, &fit_window);
    if (!m_window.sync_embedded_size())
    {
        m_closed = true;
        (void)bridge.flush_committed();
        m_window.close();
        m_ready = false;
        return;
    }
    m_window.poll_events();
    if (IsKeyPressed(KEY_F5))
    {
        m_performance_overlay.toggle();
        ps2::gs::gpu::set_performance_overlay(m_performance_overlay.visible()
            ? &m_performance_overlay.text() : nullptr);
    }
    if (IsKeyPressed(KEY_F6))
    {
        ee::runtime_profile_set_enabled(!ee::g_runtime_profile.m_enabled);
    }
    if (IsKeyPressed(KEY_F7))
    {
        m_gpu_profile_enabled = !m_gpu_profile_enabled;
        if (!ps2::gs::gpu::set_command_profile_enabled(m_gpu_profile_enabled))
        {
            m_gpu_profile_enabled = false;
            std::fprintf(stderr, "GPU profiling unavailable or could not open gpu-profile-live.txt\n");
        }
    }
    if (IsKeyPressed(KEY_F8))
    {
        m_pc_profile_toggle_requested = true;
    }
    if (m_window.should_close())
    {
        if (iop_hardware != nullptr)
        {
            iop_hardware->set_sio2_pad0_input(0u, 128u, 128u, 128u, 128u);
        }
        m_closed = true;
        (void)bridge.flush_committed();
        m_window.close();
        m_ready = false;
        return;
    }

    if (iop_hardware != nullptr)
    {
        poll_controller(*iop_hardware);
    }

    const auto [width, height] = m_window.framebuffer_size();
    if (width <= 0 || height <= 0)
    {
        return;
    }
    if (!bridge.resize_surface(
            static_cast<uint32_t>(width),
            static_cast<uint32_t>(height)))
    {
        return;
    }

    if (m_performance_overlay.visible() || m_performance_overlay.recording())
    {
        auto current = counters;
        current.m_crt_mode = crt_mode;
        current.m_fields = field_count;
        current.m_presentations = m_presentations;
        if (m_performance_overlay.sample(now, current) && m_performance_overlay.visible())
        {
            ps2::gs::gpu::set_performance_overlay(&m_performance_overlay.text());
        }
    }

    if (advanced)
    {
        m_last_fields = field_count;
        // Count the actual window attempt separately from the guest field
        // count. A native surface/present failure is not a guest event.
        const bool supported = bridge.supports_display(registers, crt_mode);
        if (m_present_policy.enabled())
        {
            const bool force = !supported || m_present_failed ||
                m_present_aspect != aspect || m_present_width != width ||
                m_present_height != height || m_present_crt != crt_mode ||
                m_present_source_width != m_display_width ||
                m_present_source_height != m_display_height ||
                m_present_smode2 != registers.m_smode2;
            m_present_aspect = aspect;
            m_present_width = width;
            m_present_height = height;
            m_present_source_width = m_display_width;
            m_present_source_height = m_display_height;
            m_present_crt = crt_mode;
            m_present_smode2 = registers.m_smode2;
            if (!m_present_policy.should_present(field_count, behind, force))
            {
                // Keep all committed guest draws/transfers and submit them
                // in order; omit only display composition and host swap.
                if (bridge.flush_committed())
                {
                    ps2::gs::gpu::flush();
                    if (probe != nullptr)
                    {
                        probe->record_policy_skip(field_count);
                    }
                    return;
                }
            }
        }
        const bool presented = bridge.present(registers, crt_mode, field_count);
        m_present_failed = !presented;
        if (supported && presented)
        {
            ++m_presentations;
        }
        if (probe != nullptr)
        {
            probe->record_present(
                field_count, supported, presented, registers, crt_mode);
        }
    }
    // Never call BeginDrawing/EndDrawing: these swap raylib's GL buffers.
}

bool c_ee_raylib_window::consume_pc_profile_toggle()
{
    const bool requested = m_pc_profile_toggle_requested;
    m_pc_profile_toggle_requested = false;
    return requested;
}
}
