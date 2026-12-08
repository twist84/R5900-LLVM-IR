#include "ee_runner_gs_capture.h"
#include "ee_runner_host_file.h"

#ifdef EE_ENABLE_WEBGPU
#include "ee_gs.h"
#include "ee_gs_display.h"
#include "ee_gs_presentation_probe.h"
#include "ee_webgpu_bridge.h"
#endif

namespace ee::runner_detail
{
bool write_gs_ppm(
    const char* path, const std::vector<uint32_t>& pixels,
    uint32_t width, uint32_t height
)
{
    if (path == nullptr || width == 0u || height == 0u ||
        static_cast<uint64_t>(width) * height != pixels.size())
    {
        return false;
    }
    FILE* output = open_host_file(path, "wb");
    if (output == nullptr)
    {
        return false;
    }
    bool success = std::fprintf(
        output, "P6\n%u %u\n255\n", width, height) > 0;
    for (uint32_t color : pixels)
    {
        const uint8_t rgb[3] =
        {
            static_cast<uint8_t>(color),
            static_cast<uint8_t>(color >> 8u),
            static_cast<uint8_t>(color >> 16u)
        };
        if (!success || std::fwrite(rgb, 1u, 3u, output) != 3u)
        {
            success = false;
            break;
        }
    }
    if (std::fclose(output) != 0)
    {
        success = false;
    }
    if (!success)
    {
        std::remove(path);
    }
    return success;
}

#ifdef EE_ENABLE_WEBGPU
bool capture_gs_field(
    s_gs_field_probe& probe, ee::c_ee_webgpu_bridge& gpu,
    const ee::c_ee_gs_state& gs,
    const ee::c_ee_gs_presentation_probe& presentation,
    const ee::s_ee_gs_display_registers& display, uint32_t crt_mode,
    uint64_t fields_started, uint64_t dispatches, uint64_t ee_cycle,
    uint32_t ee_pc)
{
    constexpr uint32_t k_max_captures = 64u;
    if (probe.m_file == nullptr || fields_started <= probe.m_last_field)
    {
        return true;
    }
    const uint64_t skipped = fields_started - probe.m_last_field - 1u;
    probe.m_last_field = fields_started;
    if (dispatches < probe.m_start_dispatch ||
        probe.m_captures >= k_max_captures)
    {
        return true;
    }
    ++probe.m_captures;
    const uint64_t present_attempts = presentation.present_attempts();
    const uint64_t present_succeeded = presentation.present_succeeded();
    const bool attempted_now =
        present_attempts > probe.m_last_present_attempts;
    const bool succeeded_now =
        present_succeeded > probe.m_last_present_succeeded;
    probe.m_last_present_attempts = present_attempts;
    probe.m_last_present_succeeded = present_succeeded;

    const uint32_t circuit = (display.m_pmode & 2u) != 0u ? 1u : 0u;
    const uint64_t selected_fb = display.m_dispfb[circuit];
    const uint64_t frames[2] =
    {
        gs.register_value(0x4cu), gs.register_value(0x4du)
    };
    const bool frame_written[2] =
    {
        gs.was_written(0x4cu), gs.was_written(0x4du)
    };
    std::fprintf(probe.m_file,
        "{\"event\":\"field_started\",\"field\":%llu,"
        "\"skipped_fields\":%llu,\"dispatches\":%llu,"
        "\"ee_cycle\":%llu,\"ee_pc\":\"0x%08x\","
        "\"guest_crt_mode\":%u,"
        "\"pmode\":\"0x%016llx\",\"smode2\":\"0x%016llx\","
        "\"dispfb1\":\"0x%016llx\",\"dispfb2\":\"0x%016llx\","
        "\"display1\":\"0x%016llx\",\"display2\":\"0x%016llx\","
        "\"selected_circuit\":%u,"
        "\"frame1\":\"0x%016llx\",\"frame2\":\"0x%016llx\","
        "\"frame1_written\":%s,\"frame2_written\":%s,"
        "\"sprite_pairs\":%llu,\"textured_sprite_pairs\":%llu,"
        "\"gpu_draws\":%llu,"
        "\"window_present_attempted\":%s,"
        "\"window_present_succeeded\":%s,"
        "\"window_present_attempts_total\":%llu,"
        "\"window_present_succeeded_total\":%llu,\"targets\":[",
        static_cast<unsigned long long>(fields_started),
        static_cast<unsigned long long>(skipped),
        static_cast<unsigned long long>(dispatches),
        static_cast<unsigned long long>(ee_cycle), ee_pc, crt_mode,
        static_cast<unsigned long long>(display.m_pmode),
        static_cast<unsigned long long>(display.m_smode2),
        static_cast<unsigned long long>(display.m_dispfb[0]),
        static_cast<unsigned long long>(display.m_dispfb[1]),
        static_cast<unsigned long long>(display.m_display[0]),
        static_cast<unsigned long long>(display.m_display[1]),
        circuit + 1u,
        static_cast<unsigned long long>(frames[0]),
        static_cast<unsigned long long>(frames[1]),
        frame_written[0] ? "true" : "false",
        frame_written[1] ? "true" : "false",
        static_cast<unsigned long long>(gs.state().m_total_sprite_pair_kicks),
        static_cast<unsigned long long>(gs.state().m_total_sprite_textured_kicks),
        static_cast<unsigned long long>(gpu.rendered_primitives()),
        attempted_now ? "true" : "false",
        succeeded_now ? "true" : "false",
        static_cast<unsigned long long>(present_attempts),
        static_cast<unsigned long long>(present_succeeded));

    static constexpr const char* k_names[3] =
    {
        "display", "frame1", "frame2"
    };
    for (uint32_t i = 0u; i < 3u; ++i)
    {
        const bool available = i == 0u || frame_written[i - 1u];
        const uint64_t raw = i == 0u ? selected_fb : frames[i - 1u];
        const ee::s_ee_gs_frame_target frame =
            ee::decode_gs_frame_target(raw);
        const uint32_t base = i == 0u
            ? static_cast<uint32_t>(raw & 0x1ffu) * 32u : frame.m_base;
        const uint32_t fbw = i == 0u
            ? static_cast<uint32_t>((raw >> 9u) & 0x3fu) : frame.m_fbw;
        const uint32_t psm = i == 0u
            ? static_cast<uint32_t>((raw >> 15u) & 0x1fu) : frame.m_psm;
        std::vector<uint32_t> pixels;
        uint32_t width = 0u;
        uint32_t height = 0u;
        const bool readback = available && (i == 0u
            ? gpu.readback(display, crt_mode, pixels, width, height)
            : gpu.readback_frame(raw, display, crt_mode,
                pixels, width, height));
        uint64_t nonblack = 0u;
        uint64_t digest = 0u;
        const bool valid = readback && ee::summarize_gs_field_pixels(
            pixels, width, height, &nonblack, &digest);
        bool ppm_written = false;
        if (valid && (!probe.m_first_ppm[i] ||
            (nonblack != 0u && !probe.m_first_nonblack_ppm[i])))
        {
            const std::string filename = probe.m_prefix +
                ".field" + std::to_string(fields_started) +
                "." + k_names[i] + ".ppm";
            ppm_written = write_gs_ppm(
                filename.c_str(), pixels, width, height);
            if (ppm_written)
            {
                probe.m_first_ppm[i] = true;
                if (nonblack != 0u)
                {
                    probe.m_first_nonblack_ppm[i] = true;
                }
            }
        }
        std::fprintf(probe.m_file,
            "%s{\"name\":\"%s\",\"available\":%s,"
            "\"base_blocks\":%u,\"fbw\":%u,\"psm\":%u,"
            "\"readback_succeeded\":%s,\"width\":%u,\"height\":%u,"
            "\"nonblack_rgb\":%llu,\"fnv1a64_rgba\":\"0x%016llx\","
            "\"ppm_written\":%s}",
            i != 0u ? "," : "", k_names[i],
            available ? "true" : "false", base, fbw, psm,
            valid ? "true" : "false", width, height,
            static_cast<unsigned long long>(nonblack),
            static_cast<unsigned long long>(digest),
            ppm_written ? "true" : "false");
    }
    std::fputs("]}\n", probe.m_file);
    return std::fflush(probe.m_file) == 0 &&
        std::ferror(probe.m_file) == 0;
}
#endif

} // namespace ee::runner_detail
