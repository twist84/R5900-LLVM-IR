#include "ee_runner_report.h"
#include "ee_runner_host_file.h"

#include "ee_runtime_profile.h"
#include "ee_scanout_clock.h"

#ifdef EE_ENABLE_WEBGPU
#include "ps2_webgpu/gs/gpu/gpu.hpp"
#endif

#include <cstdio>

namespace ee::runner_detail
{
const char* exit_name(uint32_t reason)
{
    switch (static_cast<ee::e_ee_exit_reason>(reason))
    {
    case ee::e_ee_exit_reason::EE_EXIT_RETURN: return "RETURN";
    case ee::e_ee_exit_reason::EE_EXIT_EXCEPTION: return "EXCEPTION";
    case ee::e_ee_exit_reason::EE_EXIT_EXTERNAL_CALL: return "EXTERNAL_CALL";
    case ee::e_ee_exit_reason::EE_EXIT_DISPATCH: return "DISPATCH";
    case ee::e_ee_exit_reason::EE_EXIT_UNSUPPORTED: return "UNSUPPORTED";
    case ee::e_ee_exit_reason::EE_EXIT_LOOP_BUDGET: return "LOOP_BUDGET";
    case ee::e_ee_exit_reason::EE_EXIT_HOST_YIELD: return "HOST_YIELD";
    case ee::e_ee_exit_reason::EE_EXIT_LEVEL2_EXCEPTION: return "LEVEL2_EXCEPTION";
    case ee::e_ee_exit_reason::EE_EXIT_EVENT_YIELD: return "EVENT_YIELD";
    default: return "UNKNOWN";
    }
}

const char* ee_cycle_source_name(ee::e_ee_cycle_source source)
{
    switch (source)
    {
    case ee::e_ee_cycle_source::VALIDATED_R5900:
        return "validated_r5900";
    case ee::e_ee_cycle_source::REFERENCE_COMPATIBILITY:
        return "reference_compatibility";
    default:
        return "unavailable";
    }
}

namespace
{
// This is a read-only summary of committed GIF PATH1/PATH2/PATH3 work. It never
// treats the current primitive's vertex count as an entire-boot total.
void write_gs_sprite_sample_json(
    FILE* output, const ee::s_ee_gs_sprite_sample& sample)
{
    std::fprintf(output,
        "{\"index\": %llu, \"context\": %u, "
        "\"prim\": \"0x%016llx\", \"effective_prim\": \"0x%016llx\", "
        "\"rgbaq\": \"0x%016llx\", "
        "\"xyz0\": \"0x%016llx\", \"xyz1\": \"0x%016llx\", "
        "\"xyoffset\": \"0x%016llx\", \"scissor\": \"0x%016llx\", "
        "\"frame\": \"0x%016llx\", \"zbuf\": \"0x%016llx\", "
        "\"test\": \"0x%016llx\"}",
        static_cast<unsigned long long>(sample.m_index),
        sample.m_context,
        static_cast<unsigned long long>(sample.m_prim),
        static_cast<unsigned long long>(sample.m_effective_prim),
        static_cast<unsigned long long>(sample.m_rgbaq),
        static_cast<unsigned long long>(sample.m_xyz0),
        static_cast<unsigned long long>(sample.m_xyz1),
        static_cast<unsigned long long>(sample.m_xyoffset),
        static_cast<unsigned long long>(sample.m_scissor),
        static_cast<unsigned long long>(sample.m_frame),
        static_cast<unsigned long long>(sample.m_zbuf),
        static_cast<unsigned long long>(sample.m_test));
}

void write_gs_diagnostics_json(FILE* output, const ee::s_ee_gs_state& gs)
{
    std::fprintf(output,
        "{\n    \"schema\": \"ee-m2-gif-gs-v1\","
        "\n    \"scope\": \"committed_gif_paths_1_2_and_3\","
        "\n    \"gpu_vram_authoritative\": %s,"
        "\n    \"accepted_batches\": %llu,"
        "\n    \"accepted_tags\": %llu,"
        "\n    \"prim_writes_total\": %llu,"
        "\n    \"vertex_writes_total\": %llu,"
        "\n    \"vertex_kicks_total\": %llu,"
        "\n    \"adc_vertices_total\": %llu,"
        "\n    \"current_primitive_vertex_writes\": %llu,"
        "\n    \"packed_events_total\": %llu,"
        "\n    \"reglist_events_total\": %llu,"
        "\n    \"ad_events_total\": %llu,"
        "\n    \"image_events_total\": %llu,"
        "\n    \"image_qwc_total\": %llu,"
        "\n    \"image_qwc_current_transfer\": %u,"
        "\n    \"pixels_current_transfer\": %u,"
        "\n    \"tag_formats\": [",
        gs.m_gpu_vram_authoritative ? "true" : "false",
        static_cast<unsigned long long>(gs.m_committed_gif_batches),
        static_cast<unsigned long long>(gs.m_tag_count),
        static_cast<unsigned long long>(gs.m_total_prim_writes),
        static_cast<unsigned long long>(gs.m_total_vertex_writes),
        static_cast<unsigned long long>(gs.m_total_vertex_kicks),
        static_cast<unsigned long long>(gs.m_total_adc_vertices),
        static_cast<unsigned long long>(gs.m_vertex_count),
        static_cast<unsigned long long>(gs.m_total_packed_events),
        static_cast<unsigned long long>(gs.m_total_reglist_events),
        static_cast<unsigned long long>(gs.m_total_ad_events),
        static_cast<unsigned long long>(gs.m_total_image_events),
        static_cast<unsigned long long>(gs.m_total_image_qwc),
        gs.m_image_qwc, gs.m_transfer_pixels_written);
    for (size_t i = 0u; i < gs.m_tag_format_counts.size(); ++i)
    {
        std::fprintf(output, "%s%llu", i ? ", " : "",
            static_cast<unsigned long long>(gs.m_tag_format_counts[i]));
    }
    std::fputs("],\n    \"primitive_types\": [", output);
    for (size_t i = 0u; i < gs.m_prim_type_counts.size(); ++i)
    {
        std::fprintf(output, "%s%llu", i ? ", " : "",
            static_cast<unsigned long long>(gs.m_prim_type_counts[i]));
    }
    std::fputs("],\n    \"packed_registers\": [", output);
    for (size_t i = 0u; i < gs.m_packed_register_counts.size(); ++i)
    {
        std::fprintf(output, "%s%llu", i ? ", " : "",
            static_cast<unsigned long long>(gs.m_packed_register_counts[i]));
    }
    std::fputs("],\n    \"ad_registers\": [", output);
    for (size_t i = 0u; i < gs.m_ad_register_counts.size(); ++i)
    {
        std::fprintf(output, "%s%llu", i ? ", " : "",
            static_cast<unsigned long long>(gs.m_ad_register_counts[i]));
    }
    std::fprintf(output,
        "],\n    \"sprite_pair_kicks_total\": %llu,"
        "\n    \"sprite_textured_kicks_total\": %llu,"
        "\n    \"sprite_nonblack_rgb_kicks_total\": %llu,"
        "\n    \"sprite_samples_first\": [",
        static_cast<unsigned long long>(gs.m_total_sprite_pair_kicks),
        static_cast<unsigned long long>(gs.m_total_sprite_textured_kicks),
        static_cast<unsigned long long>(gs.m_total_sprite_nonblack_rgb_kicks));
    const uint64_t cap = ee::s_ee_gs_state::k_sprite_sample_capacity;
    const size_t count = static_cast<size_t>(
        gs.m_total_sprite_pair_kicks < cap ? gs.m_total_sprite_pair_kicks : cap
    );
    for (size_t i = 0u; i < count; ++i)
    {
        std::fputs(i == 0u ? "\n      " : ",\n      ", output);
        write_gs_sprite_sample_json(output, gs.m_first_sprite_samples[i]);
    }
    std::fputs(count ? "\n    ],\n    \"sprite_samples_last\": [" :
        "],\n    \"sprite_samples_last\": [", output);
    const uint64_t first = gs.m_total_sprite_pair_kicks - count;
    for (size_t i = 0u; i < count; ++i)
    {
        const uint64_t index = first + i;
        std::fputs(i == 0u ? "\n      " : ",\n      ", output);
        write_gs_sprite_sample_json(output,
            gs.m_recent_sprite_samples[index % cap]);
    }
    std::fputs(count ? "\n    ],\n    \"limitations\": [" :
        "],\n    \"limitations\": [", output);
    std::fputs(
        "\"does_not_include_unexecuted_vu1_path1_xgkick\", "
        "\"does_not_imply_rasterization_or_present\", "
        "\"samples_are_bounded_committed_path1_path2_path3_sprite_pairs\", "
        "\"coordinates_and_registers_are_uninterpreted_raw_gs_values\", "
        "\"current_primitive_and_transfer_counters_reset\"]\n  }", output);
}

// Parser instances are distinct: VU1 XGKICK -> PATH1, VIF1 DIRECT ->
// PATH2, and GIF DMA channel 2 -> PATH3. A valid VIF1 DMA without a
// resulting GIF packet does not increment either PATH1 or PATH2.
void write_gif_path_counters_json(
    FILE* output, const char* name,
    const ee::s_ee_gif_path_counters& counters, bool comma)
{
    std::fprintf(output,
        "%s\n      \"%s\": {"
        "\"accepted_batches\": %llu, \"rejected_batches\": %llu, "
        "\"accepted_input_qwc\": %llu, "
        "\"committed_tags\": %llu, "
        "\"committed_prim_events\": %llu, "
        "\"committed_packed_events\": %llu, "
        "\"committed_reglist_events\": %llu, "
        "\"committed_image_events\": %llu, "
        "\"committed_image_qwc\": %llu, "
        "\"image_payload_digest_enabled\": %s, "
        "\"committed_image_nonzero_bytes\": ",
        comma ? "," : "", name,
        static_cast<unsigned long long>(counters.m_accepted_batches),
        static_cast<unsigned long long>(counters.m_rejected_batches),
        static_cast<unsigned long long>(counters.m_input_qwc),
        static_cast<unsigned long long>(counters.m_tags),
        static_cast<unsigned long long>(counters.m_primitive_events),
        static_cast<unsigned long long>(counters.m_packed_events),
        static_cast<unsigned long long>(counters.m_reglist_events),
        static_cast<unsigned long long>(counters.m_image_events),
        static_cast<unsigned long long>(counters.m_image_qwc),
        counters.m_image_payload_digest_enabled ? "true" : "false");
    if (counters.m_image_payload_digest_enabled)
    {
        std::fprintf(output, "%llu, \"committed_image_payload_fnv1a64\": %llu}",
            static_cast<unsigned long long>(counters.m_image_nonzero_bytes),
            static_cast<unsigned long long>(counters.m_image_payload_fnv1a64));
    }
    else
    {
        std::fputs("null, \"committed_image_payload_fnv1a64\": null}", output);
    }
}

void write_gif_paths_json(
    FILE* output, const ee::c_ee_gif_path3& path1,
    const ee::c_ee_gif_path3& path2, const ee::c_ee_gif_path3& path3)
{
    std::fputs(
        "{\n    \"schema\": \"ee-gif-path-provenance-v1\","
        "\n    \"scope\": \"parser_accepted_committed_gs_sink_events\","
        "\n    \"paths\": {", output);
    write_gif_path_counters_json(output, "vu1_xgkick_path1",
        path1.counters(), false);
    write_gif_path_counters_json(output, "vif1_direct_path2",
        path2.counters(), true);
    write_gif_path_counters_json(output, "gif_dma_path3",
        path3.counters(), true);
    std::fputs(
        "\n    },\n    \"limitations\": ["
        "\"accepted_batches_are_parser_consume_calls_not_complete_packets\", "
        "\"input_qwc_is_consumed_gif_bytes_not_whole_vif_dma\", "
        "\"zero_counts_do_not_imply_guest_never_attempted_path\"]\n  }",
        output);
}

void write_vif1_producer_json(FILE* output, const ee::c_ee_vif1& vif1)
{
    const ee::c_ee_vif1::s_diagnostic& detail = vif1.diagnostic();
    const auto& commands = detail.m_committed_opcodes;
    const unsigned long long vu_starts =
        static_cast<unsigned long long>(
            commands[0x14u] + commands[0x15u] + commands[0x17u]);
    // Counts only fully committed VIF1 commands. Rejected DMA attempts
    // may include repeated retries of the very same guest packet.
    std::fprintf(output,
        "{\n    \"schema\": \"ee-vif1-graphics-producer-v1\","
        "\n    \"scope\": \"committed_vif_commands_and_attempted_rejections\","
        "\n    \"committed_commands\": %u,"
        " \"pending_words\": %u,"
        "\n    \"mpg_uploads\": %u,"
        " \"unpack_commands\": %u,"
        " \"direct_qwc\": %u,"
        "\n    \"mscal\": %llu,"
        " \"mscalf\": %llu,"
        " \"mscnt\": %llu,"
        " \"vu_program_starts\": %llu,"
        "\n    \"flushe\": %llu,"
        " \"flush\": %llu,"
        " \"flusha\": %llu,"
        "\n    \"direct\": %llu,"
        " \"directhl\": %llu,"
        "\n    \"vu_start_attempts\": %llu,"
        " \"vu_start_rejections\": %llu,"
        " \"last_vu_start_command\": %u,"
        " \"last_rejected_vu_start_command\": %u,"
        " \"last_rejected_vu_pc\": %u,"
        " \"last_rejected_vu_lower\": %u,"
        " \"last_rejected_vu_upper\": %u,"
        " \"last_rejected_vu_steps\": %u,"
        " \"last_kick_reject\": %u,"
        " \"last_kick_address\": %u,"
        " \"last_kick_tag_address\": %u,"
        " \"last_kick_packet_qwc\": %u,"
        " \"last_kick_staged_qwc\": %u,"
        " \"last_kick_tag\": \"0x%016llx\","
        " \"last_rejected_staged_mpg\": %u,"
        " \"last_rejected_staged_unpack\": %u,"
        "\n    \"rejected_dma_attempts\": %llu,"
        " \"first_rejection\": %u,"
        " \"first_rejected_command\": %u,"
        " \"last_rejection\": %u,"
        " \"last_rejected_command\": %u,"
        " \"last_vu_pc\": %u,"
        " \"last_vu_lower\": %u,"
        " \"last_vu_upper\": %u"
        "\n  }",
        detail.m_commands, detail.m_pending_words,
        detail.m_mpg_uploads, detail.m_unpack_commands, detail.m_direct_qwc,
        static_cast<unsigned long long>(commands[0x14u]),
        static_cast<unsigned long long>(commands[0x15u]),
        static_cast<unsigned long long>(commands[0x17u]), vu_starts,
        static_cast<unsigned long long>(commands[0x10u]),
        static_cast<unsigned long long>(commands[0x11u]),
        static_cast<unsigned long long>(commands[0x13u]),
        static_cast<unsigned long long>(commands[0x50u]),
        static_cast<unsigned long long>(commands[0x51u]),
        static_cast<unsigned long long>(detail.m_vu_start_attempts),
        static_cast<unsigned long long>(detail.m_vu_start_rejections),
        detail.m_last_vu_start_code, detail.m_last_rejected_vu_start_code,
        detail.m_last_rejected_vu_pc, detail.m_last_rejected_vu_lower,
        detail.m_last_rejected_vu_upper, detail.m_last_rejected_vu_steps,
        static_cast<uint32_t>(detail.m_last_rejected_vu_issue.m_kick_reject),
        detail.m_last_rejected_vu_issue.m_kick_address,
        detail.m_last_rejected_vu_issue.m_kick_tag_address,
        detail.m_last_rejected_vu_issue.m_kick_packet_qwc,
        detail.m_last_rejected_vu_issue.m_kick_staged_qwc,
        static_cast<unsigned long long>(detail.m_last_rejected_vu_issue.m_kick_tag),
        detail.m_last_rejected_staged_mpg, detail.m_last_rejected_staged_unpack,
        static_cast<unsigned long long>(detail.m_rejected_batches),
        static_cast<uint32_t>(detail.m_first_rejection),
        detail.m_first_rejected_code,
        static_cast<uint32_t>(detail.m_reason), detail.m_code,
        detail.m_vu_pc, detail.m_vu_lower, detail.m_vu_upper);
}

} // namespace

bool write_report(
    const char* path,
    const ee::elf_loader& image,
    const ee::s_ee_cpu_state& cpu,
    uint32_t entry,
    uint64_t dispatched,
    uint64_t instruction_attempts,
    const ee::s_ee_runtime& runtime,
    ee::c_ee_hw_bus& hardware,
    const ee::c_ee_vsync_flags& vsync_flags,
    uint32_t reason,
    uint32_t status,
    const ee::c_bounded_diagnostic_history<s_dispatch_sample, k_report_history_limit>& history,
    const std::vector<s_syscall_sample>& syscall_history,
    const ee::s_ee_gs_state& gs,
    const ee::c_ee_gif_path3& gif_path1,
    const ee::c_ee_gif_path3& gif_path2,
    const ee::c_ee_gif_path3& gif_path3,
    const ee::c_ee_vif1& vif1,
    const ee::c_ee_gs_presentation_probe& graphics_probe,
    const iop::c_iop_guest_fault_probe& iop_fault_probe,
    const iop::c_kernel* guest_iop_kernel,
    const ee::c_ee_sdbz_dma_wait_probe& dma_wait_probe,
    const ee::c_ee_sdbz_pad_return_probe& pad_return_probe,
    const ee::c_ee_sdbz_spawn_probe& spawn_probe,
    const ee::c_ee_dispatch_hotspots& hotspots,
    bool in_progress
)
{
    ee::c_runtime_profile_scope report_profile_scope(ee::e_runtime_profile_id::report_snapshot_body);
    FILE* output = open_host_file(path, "wb");
    if (output == nullptr)
    {
        std::fprintf(stderr, "failed to create runner report: %s\n", path);
        return false;
    }
    const uint32_t cause = cpu.m_cop0[13];
    const uint32_t epc = cpu.m_cop0[14];
    uint32_t instruction = 0;
    const bool has_instruction = image.read32_at(epc, &instruction);
    std::fprintf(output,
        "{\n  \"schema\": \"ee-game-run-report-v1\","
        "\n  \"snapshot_kind\": \"%s\","
        "\n  \"entry_pc\": %u, \"final_pc\": %u,"
        "\n  \"dispatches\": %llu, \"exit_reason\": %u,"
        "\n  \"exit_name\": \"%s\", \"dispatch_status\": %u,"
        "\n  \"cop0_cause\": %u, \"cop0_epc\": %u,"
        "\n  \"cop0_status\": %u, \"bad_vaddr\": %u,"
        "\n  \"epc_instruction\": ",
        in_progress ? "in_progress" : "stopped",
        entry, cpu.m_pc, static_cast<unsigned long long>(dispatched),
        reason, exit_name(reason), status, cause, epc,
        cpu.m_cop0[12], cpu.m_cop0[8]);
    if (has_instruction)
    {
        std::fprintf(output, "%u", instruction);
    }
    else
    {
        std::fputs("null", output);
    }
    std::fprintf(output, ",\n  \"guest_instruction_attempts\": %llu",
                 static_cast<unsigned long long>(instruction_attempts));
    // A zero clock is not proof of calibrated R5900 execution.
    std::fprintf(output,
        ",\n  \"ee_cycle_source\": \"%s\""
        ",\n  \"ee_cycles\": %llu"
        ",\n  \"reference_instruction_slots\": %llu"
        ",\n  \"hle_timing_boundaries\": %llu"
        ",\n  \"timing_observer_failed\": %s"
        ",\n  \"scheduler_yields\": %llu"
        ",\n  \"next_gs_field_cycle\": %llu"
        ",\n  \"gs_fields_started\": %llu"
        ",\n  \"gs_csr\": %llu"
        ",\n  \"intc_stat\": %u, \"intc_mask\": %u"
        ",\n  \"vsync_flag_address\": %u, \"vsync_csr_address\": %u",
        ee_cycle_source_name(runtime.m_ee_cycle_scheduler.source()),
        static_cast<unsigned long long>(runtime.m_ee_cycle_scheduler.current_cycle()),
        static_cast<unsigned long long>(runtime.m_reference_instruction_slots),
        static_cast<unsigned long long>(runtime.m_hle_timing_boundaries),
        runtime.m_timing_observer_failed != 0u ? "true" : "false",
        static_cast<unsigned long long>(runtime.m_ee_cycle_scheduler.scheduler_yields()),
        static_cast<unsigned long long>(hardware.scanout().next_field_cycle()),
        static_cast<unsigned long long>(hardware.scanout().fields_started()),
        static_cast<unsigned long long>(hardware.scanout().csr()),
        hardware.intc().status(), hardware.intc().mask(),
        vsync_flags.flag_address(), vsync_flags.csr_address());
    std::fputs(",\n  \"gpr_lo\": [", output);
    for (uint32_t i = 0; i < 32; ++i)
    {
        std::fprintf(output, "%s%llu", i ? ", " : "",
            static_cast<unsigned long long>(cpu.m_gpr[i].m_lo));
    }
    std::fputs("],\n  \"history\": [", output);
    for (size_t i = 0; i < history.size(); ++i)
    {
        const auto& item = history[i];
        std::fprintf(output,
            "%s\n    {\"dispatch\": %llu, \"from_pc\": %u,"
            " \"to_pc\": %u, \"reason\": %u, \"status\": %u,"
            " \"s0_before\": %u, \"s0_after\": %u,"
            " \"s1_before\": %u, \"s1_after\": %u,"
            " \"s2_before\": %u, \"s2_after\": %u}",
            i ? "," : "", static_cast<unsigned long long>(item.m_index),
            item.m_from, item.m_to, item.m_reason, item.m_status,
            item.m_s0_before, item.m_s0_after,
            item.m_s1_before, item.m_s1_after,
            item.m_s2_before, item.m_s2_after);
    }
    std::fputs(history.empty() ? "]," : "\n  ],", output);
    std::fputs("\n  \"syscall_history\": [", output);
    for (size_t i = 0; i < syscall_history.size(); ++i)
    {
        const auto& item = syscall_history[i];
        std::fprintf(output,
            "%s\n    {\"dispatch\": %llu, \"service\": %u,"
            " \"handler\": %u, \"resume_pc\": %u,"
            " \"a0\": %u, \"a1\": %u, \"a2\": %u, \"a3\": %u,"
            " \"v0\": %u, \"returned\": %s}",
            i ? "," : "", static_cast<unsigned long long>(item.m_dispatch),
            item.m_service, item.m_handler, item.m_resume,
            item.m_a0, item.m_a1, item.m_a2, item.m_a3,
            item.m_v0, item.m_returned ? "true" : "false");
    }
    std::fputs(syscall_history.empty() ? "]," : "\n  ],", output);
    std::fputs("\n  \"m2_runtime\": ", output);
    hotspots.write_json(output);
    std::fputs(",\n  \"m2_gif_gs\": ", output);
    write_gs_diagnostics_json(output, gs);
    std::fputs(",\n  \"m2_gif_paths\": ", output);
    write_gif_paths_json(output, gif_path1, gif_path2, gif_path3);
    std::fputs(",\n  \"m2_vif1_producer\": ", output);
    write_vif1_producer_json(output, vif1);
    std::fputs(",\n  \"m2_gs_presentation\": ", output);
    graphics_probe.write_json(output, hardware.scanout().fields_started());
    std::fputs(",\n  \"m2_iop_guest_fault\": ", output);
    iop_fault_probe.write_json(output);
    // Observe actual IOP SIO2 transactions, not module-load success.
    // A virtual neutral pad does not imply the game has polled a button.
    std::fputs(",\n  \"m2_iop_sio2\": ", output);
    if (guest_iop_kernel == nullptr)
    {
        std::fputs("null", output);
    }
    else
    {
        const iop::c_hw& sio2 = guest_iop_kernel->hardware();
        const iop::c_hw::s_sio2_diagnostics detail =
            sio2.sio2_diagnostics();
        std::fprintf(output,
            "{\"schema\":\"ee-iop-sio2-input-observation-v1\","
            "\"ctrl_starts\":%u,\"packets\":%u,"
            "\"completed_transfers\":%u,"
            "\"transfer_requested\":%s,"
            "\"pending_tx_bytes\":%zu,"
            "\"queued_rx_bytes\":%zu,"
            "\"empty_rx_reads\":%u,"
            "\"pad0_polls\":%u,\"pad0_cross_pressed_polls\":%u,"
            "\"pad0_cross_first_poll\":%u,"
            "\"pad0_cross_poll_count\":%u,"
            "\"pad0_cross_bytes_pio_read\":%u,"
            "\"pad0_cross_bytes_dma_written\":%u,"
            "\"pad0_cross_bytes_fifo_discarded\":%u,"
            "\"packet_index\":%u,\"ctrl_word\":%u,\"stat_word\":%u,"
            "\"intr_word\":%u,"
            "\"last_rejection\":\"%s\",\"last_rejection_code\":%u,"
            "\"rejected_starts\":%u,"
            "\"send3\":[",
            sio2.sio2_ctrl_starts(),
            sio2.sio2_packets(),
            sio2.sio2_completed_transfers(),
            sio2.sio2_transfer_requested() ? "true" : "false",
            detail.m_tx_bytes, detail.m_rx_bytes,
            detail.m_empty_rx_reads,
            detail.m_pad0_polls, detail.m_pad0_cross_pressed_polls,
            detail.m_pad0_cross_first_poll, detail.m_pad0_cross_poll_count,
            detail.m_pad0_cross_bytes_pio_read,
            detail.m_pad0_cross_bytes_dma_written,
            detail.m_pad0_cross_bytes_fifo_discarded,
            detail.m_packet_index, detail.m_ctrl, detail.m_stat,
            detail.m_intr, sio2.sio2_rejection_name(),
            static_cast<uint32_t>(detail.m_last_rejection),
            detail.m_rejected_starts);
        for (uint32_t index = 0u; index < 4u; ++index)
        {
            std::fprintf(output, "%s%u",
                index != 0u ? "," : "", detail.m_send3[index]);
        }
        std::fputs("],\"dma11\":[", output);
        for (uint32_t index = 0u; index < 3u; ++index)
        {
            std::fprintf(output, "%s%u",
                index != 0u ? "," : "", detail.m_dma11[index]);
        }
        std::fputs("],\"dma12\":[", output);
        for (uint32_t index = 0u; index < 3u; ++index)
        {
            std::fprintf(output, "%s%u",
                index != 0u ? "," : "", detail.m_dma12[index]);
        }
        std::fprintf(output,
            "],\"last_start_guest_pc\":%u,"
            "\"last_start_guest_ra\":%u,"
            "\"packets_at_last_start\":%u,"
            "\"tx_bytes_at_last_start\":%zu,"
            "\"rx_bytes_at_last_start\":%zu,"
            "\"first_packets\":[",
            detail.m_last_start_guest_pc,
            detail.m_last_start_guest_ra,
            detail.m_packets_at_last_start,
            detail.m_tx_bytes_at_last_start,
            detail.m_rx_bytes_at_last_start);
        for (uint32_t index = 0u;
             index < detail.m_first_packet_count; ++index)
        {
            const iop::c_hw::s_sio2_packet_observation& packet =
                detail.m_first_packets[index];
            std::fprintf(output,
                "%s{\"port\":%u,\"send3\":%u,"
                "\"input_size\":%u,\"output_size\":%u,"
                "\"first_tx_byte\":%u,\"command\":%u,"
                "\"pad_present\":%s}",
                index != 0u ? "," : "",
                packet.m_port, packet.m_send3,
                packet.m_input_size, packet.m_output_size,
                packet.m_first_tx_byte, packet.m_command,
                packet.m_pad_present ? "true" : "false");
        }
        std::fputs(
            "],\"limitations\":["
            "\"hardware_counters_not_pad_button_state\","
            "\"module_load_does_not_prove_controller_poll\","
            "\"rejected_ctrl_start_does_not_raise_irq17\"]}",
            output);
    }
    std::fputs(",\n  \"m2_sdbz_dma_wait\": ", output);
    dma_wait_probe.write_json(output);
    std::fputs(",\n  \"m2_sdbz_ee_pad_return\": ", output);
    pad_return_probe.write_json(output);
    std::fputs(",\n  \"sdbz_spawn_boundaries\": ", output);
    spawn_probe.write_json(output);
    // Finish the report-body scope before serializing the profile so
    // completed child counters and covered time remain consistent.
    // Profile serialization and final stream close remain uninstrumented.
    report_profile_scope.stop();
    std::fputs(",\n  \"vu1_aot\": ", output);
    vif1.write_aot_json(output);
    std::fputs(",\n  \"vu1_worker\": ", output);
    vif1.write_worker_json(output);
    if (hardware.dmac().vif1_join_profile_enabled())
    {
        std::fputs(",\n  \"vif1_join_profile\": ", output);
        hardware.dmac().vif1_join_profile().write_json(output);
        std::fputs(",\n  \"vif1_dependency_profile\": ", output);
        hardware.dmac().vif1_dependency_profile().write_json(output);
    }
    std::fputs(",\n  \"runtime_profile\": ", output);
    ee::s_gpu_timestamp_profile gpu_timestamps{};
#ifdef EE_ENABLE_WEBGPU
    // Snapshot the last published counters without touching the device
    // or joining an active GS worker at periodic report boundaries.
    gpu_timestamps = ps2::gs::gpu::timestamp_profile();
#endif
    ee::write_runtime_profile_json(output, dispatched, hardware.scanout().fields_started(),
        graphics_probe.present_succeeded(), gpu_timestamps);
    if (ee::g_runtime_profile.m_enabled)
    {
        // Retain phase deltas in the archived replay log, even though
        // the periodic JSON report itself is overwritten.
        ee::write_runtime_profile_interval(stderr, dispatched,
            runtime.m_ee_cycle_scheduler.current_cycle(),
            hardware.scanout().fields_started(), graphics_probe.present_succeeded(),
            !in_progress, ee::t_runtime_profile_clock::now(), gpu_timestamps);
    }
    std::fputs("\n}\n", output);
    const bool no_write_error = std::ferror(output) == 0;
    const bool closed = std::fclose(output) == 0;
    const bool ok = no_write_error && closed;
    if (!ok)
    {
        std::fprintf(stderr, "failed to write complete runner report: %s\n", path);
    }
    return ok;
}

} // namespace ee::runner_detail
