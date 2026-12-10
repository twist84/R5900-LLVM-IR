cmake_minimum_required(VERSION 4.5.1)
project(ps2_recompiler LANGUAGES C CXX)

# The superproject may own the PS2 test suite and host tooling. Standalone
# builds retain the local directories and their existing behaviour.
set(R5900_TESTS_DIR "${PROJECT_SOURCE_DIR}/tests" CACHE PATH "R5900 test sources")
set(R5900_TOOLS_DIR "${PROJECT_SOURCE_DIR}/tools" CACHE PATH "R5900 host tooling")
set(R5900_WORKSPACE_DIR "${PROJECT_SOURCE_DIR}" CACHE PATH "R5900 workspace for generated assets")

option(BUILD_TESTING "Build and register R5900 tests and fixtures" ON)
if(BUILD_TESTING)
    enable_testing()
endif()

option(EE_MSVC_WARNINGS_AS_ERRORS "Treat project MSVC compiler warnings as errors" ON)
option(EE_CLANG_WARNINGS_AS_ERRORS "Treat project Clang compiler warnings as errors" ON)
option(EE_ENABLE_PROFILING_SYMBOLS "Emit Windows CodeView/PDB symbols without changing optimisation flags" OFF)

option(EE_ENABLE_OPENPS2BIOS_SOURCE "Enable the patched OpenPS2BIOS source build target" OFF)

if(EE_ENABLE_OPENPS2BIOS_SOURCE)
    include(cmake/OpenPS2BIOS.cmake)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# No project target uses C++ modules. Avoid unnecessary dependency scans.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# The parent checkout supplies the shared lifter. Standalone builds use the
# same pinned shared revision without fetching the parent's submodules.
if(NOT TARGET mips_ir_lifter)
    include(FetchContent)
    FetchContent_Declare(mips_shared
        GIT_REPOSITORY https://github.com/twist84/MIPS-To-LLVM-IR-To-C.git
        GIT_TAG 807a650fc85adea246f1fb7b7e4defd92a4e38d2
        GIT_SUBMODULES ""
        SOURCE_SUBDIR common)
    FetchContent_MakeAvailable(mips_shared)
endif()

# Use the LLVM-provided clang/clang++ and lld-link when available. LLVM is kept
# optional: the core decoder/runtime build without LLVM (PLAN.md section 6).
if(NOT CMAKE_C_COMPILER)
    set(CMAKE_C_COMPILER "clang")
endif()
if(NOT CMAKE_CXX_COMPILER)
    set(CMAKE_CXX_COMPILER "clang++")
endif()

if(EXISTS "/usr/bin/ld.lld" OR EXISTS "/usr/local/bin/ld.lld")
  set(CMAKE_EXE_LINKER_FLAGS "-fuse-ld=lld")
  set(CMAKE_SHARED_LINKER_FLAGS "-fuse-ld=lld")
  set(CMAKE_MODULE_LINKER_FLAGS "-fuse-ld=lld")
endif()

include_directories(include include/ee src/llvm src/lift src/runtime)

option(EE_APPROXIMATE_FMAC_PRODUCT "Legacy opt-in for V5 approximate arithmetic" OFF)
set(EE_ARITHMETIC_POLICY "legacy" CACHE STRING "Arithmetic policy: legacy, strict, v5, aggressive, mixed-add, estimate-x86-64, native-efu")
set_property(CACHE EE_ARITHMETIC_POLICY PROPERTY STRINGS legacy strict v5 aggressive mixed-add estimate-x86-64 native-efu)
if(EE_ARITHMETIC_POLICY STREQUAL "strict")
    if(EE_APPROXIMATE_FMAC_PRODUCT)
        message(FATAL_ERROR "strict policy conflicts with EE_APPROXIMATE_FMAC_PRODUCT")
    endif()
elseif(EE_ARITHMETIC_POLICY STREQUAL "v5" OR EE_ARITHMETIC_POLICY STREQUAL "aggressive" OR
       EE_ARITHMETIC_POLICY STREQUAL "mixed-add" OR EE_ARITHMETIC_POLICY STREQUAL "estimate-x86-64" OR EE_ARITHMETIC_POLICY STREQUAL "native-efu")
    set(EE_APPROXIMATE_FMAC_PRODUCT ON)
elseif(NOT EE_ARITHMETIC_POLICY STREQUAL "legacy")
    message(FATAL_ERROR "Unknown EE_ARITHMETIC_POLICY: ${EE_ARITHMETIC_POLICY}")
endif()

add_library(ee_core STATIC
    src/ee/decoder.cpp
    src/ee/opcode_tables.cpp
    src/ee/function_analyzer.cpp
    src/ee/recompiled_functions.cpp
    src/ee/ee_dispatcher.cpp
    src/elf/elf_loader.cpp
    src/llvm/llvm_context.cpp
    src/llvm/module_builder.cpp
    src/llvm/module_builder_memory.cpp
    src/llvm/module_builder_registers.cpp
    src/llvm/module_builder_mmi.cpp
    src/llvm/module_builder_scalar.cpp
    src/llvm/module_builder_instruction.cpp
    src/llvm/module_builder_block.cpp
    src/llvm/module_builder_cfg.cpp
    src/llvm/module_builder_optimize.cpp
    src/llvm/object_emitter.cpp
    src/lift/instruction_lifter.cpp
    src/lift/native_codegen.cpp
    src/runtime/ee_memory.cpp
    src/runtime/ee_ram_interpreter.cpp
    src/runtime/ee_strict_native_word.cpp
    src/runtime/ee_unaligned.cpp
    src/runtime/ee_intc.cpp
    src/runtime/ee_dmac.cpp
    src/runtime/ee_gif.cpp
    src/runtime/ee_vif1.cpp
    src/runtime/ipu/ee_ipu.cpp
    src/runtime/ee_vu1.cpp
    src/runtime/ee_vu1_worker.cpp
    src/runtime/ee_vu1_ir.cpp
    src/runtime/ee_vu1_aot.cpp
    src/runtime/ee_gs.cpp
    src/runtime/ee_gs_display.cpp
    src/runtime/ee_exceptions.cpp
    src/runtime/ee_vu0.cpp
    src/runtime/ee_vsync_flags.cpp
    src/runtime/ee_scanout_clock.cpp
    src/runtime/ee_cycle_scheduler.cpp
)
find_package(Threads REQUIRED)
target_link_libraries(ee_core PUBLIC Threads::Threads)
if(CMAKE_DL_LIBS)
    target_link_libraries(ee_core PUBLIC ${CMAKE_DL_LIBS})
endif()

# Standalone IOP R3000A interpreter, initially isolated from the EE
# runner until module loading, timing and SIF transport are integrated.
add_library(iop_cpu STATIC
    src/iop/iop_cpu.cpp
    src/iop/iop_guest_fault_probe.cpp
    src/iop/iop_hw.cpp
    src/iop/iop_memory_card.cpp
    src/iop/iop_spu2.cpp
    src/iop/irx_loader.cpp
    src/iop/iop_aot.cpp
    src/iop/iop_kernel.cpp
    src/iop/iop_kernel_hle_bridge.cpp
    src/iop/iop_sysclib_strings.cpp
    src/iop/iop_sifman_bridge.cpp
    src/iop/iop_sif1_bridge.cpp
    src/iop/iop_sif1_dma_transport.cpp
    src/iop/iop_sif0_dma_transport.cpp
    src/iop/iop_sifcmd_bridge.cpp
    src/iop/iop_disc_loader.cpp
    src/iop/iop_cdvd.cpp
    src/iop/iop_folder_sector_source.cpp
    src/iop/iop_cdvdman_bridge.cpp
    src/iop/iop_sif_rpc_bridge.cpp
)
target_include_directories(iop_cpu PUBLIC ${PROJECT_SOURCE_DIR}/src/iop)
if(BUILD_TESTING)
    add_executable(iop_cpu_test ${R5900_TESTS_DIR}/smoke/iop_cpu_test.cpp)
    target_link_libraries(iop_cpu_test PRIVATE iop_cpu)
    add_executable(iop_guest_fault_probe_test
        ${R5900_TESTS_DIR}/smoke/iop_guest_fault_probe_test.cpp)
    target_link_libraries(iop_guest_fault_probe_test PRIVATE iop_cpu)
    add_executable(iop_rom0_boot_test ${R5900_TESTS_DIR}/smoke/iop_rom0_boot_test.cpp)
    target_link_libraries(iop_rom0_boot_test PRIVATE iop_cpu)
    add_executable(iop_hw_test ${R5900_TESTS_DIR}/smoke/iop_hw_test.cpp)
    target_link_libraries(iop_hw_test PRIVATE iop_cpu)
    add_executable(iop_timer5_exception_test ${R5900_TESTS_DIR}/smoke/iop_timer5_exception_test.cpp)
    target_link_libraries(iop_timer5_exception_test PRIVATE iop_cpu)
    add_executable(iop_dma_icr_test ${R5900_TESTS_DIR}/smoke/iop_dma_icr_test.cpp)
    target_link_libraries(iop_dma_icr_test PRIVATE iop_cpu)
    add_executable(iop_dma_global_enable_test ${R5900_TESTS_DIR}/smoke/iop_dma_global_enable_test.cpp)
    target_link_libraries(iop_dma_global_enable_test PRIVATE iop_cpu)
    add_executable(iop_dma_sif_channels_test ${R5900_TESTS_DIR}/smoke/iop_dma_sif_channels_test.cpp)
    target_link_libraries(iop_dma_sif_channels_test PRIVATE iop_cpu)
    add_executable(sif1_dma_registers_test ${R5900_TESTS_DIR}/smoke/sif1_dma_registers_test.cpp)
    target_link_libraries(sif1_dma_registers_test PRIVATE iop_cpu ee_core)
    add_executable(sif1_ee_to_iop_test ${R5900_TESTS_DIR}/smoke/sif1_ee_to_iop_test.cpp)
    target_link_libraries(sif1_ee_to_iop_test PRIVATE iop_cpu ee_core)
    add_executable(sif1_ee_chain_test ${R5900_TESTS_DIR}/smoke/sif1_ee_chain_test.cpp)
    target_link_libraries(sif1_ee_chain_test PRIVATE iop_cpu ee_core)
    add_executable(sif0_iop_to_ee_test ${R5900_TESTS_DIR}/smoke/sif0_iop_to_ee_test.cpp)
    target_link_libraries(sif0_iop_to_ee_test PRIVATE iop_cpu ee_core)
    add_executable(sif_dma_roundtrip_test ${R5900_TESTS_DIR}/smoke/sif_dma_roundtrip_test.cpp)
    target_link_libraries(sif_dma_roundtrip_test PRIVATE iop_cpu ee_core)
    add_executable(sif0_dma_invalid_tags_test ${R5900_TESTS_DIR}/smoke/sif0_dma_invalid_tags_test.cpp)
    target_link_libraries(sif0_dma_invalid_tags_test PRIVATE iop_cpu ee_core)
    add_executable(sif1_dma_invalid_tags_test ${R5900_TESTS_DIR}/smoke/sif1_dma_invalid_tags_test.cpp)
    target_link_libraries(sif1_dma_invalid_tags_test PRIVATE iop_cpu ee_core)
    add_executable(iop_sif_handoff_test ${R5900_TESTS_DIR}/smoke/iop_sif_handoff_test.cpp)
    target_link_libraries(iop_sif_handoff_test PRIVATE iop_cpu)
    add_executable(iop_sif_mmio_link_test ${R5900_TESTS_DIR}/smoke/iop_sif_mmio_link_test.cpp)
    target_link_libraries(iop_sif_mmio_link_test PRIVATE iop_cpu ee_core)
endif()
add_executable(iop_rom0_runner src/tools/iop_rom0_runner_main.cpp)
target_link_libraries(iop_rom0_runner PRIVATE iop_cpu)
add_executable(iop_rom0_sif_integration src/tools/iop_rom0_sif_integration_main.cpp)
target_link_libraries(iop_rom0_sif_integration PRIVATE iop_cpu ee_core)
if(BUILD_TESTING)
    add_executable(iop_irx_loader_test ${R5900_TESTS_DIR}/smoke/iop_irx_loader_test.cpp)
    target_link_libraries(iop_irx_loader_test PRIVATE iop_cpu)
    add_executable(iop_irx_export_link_test ${R5900_TESTS_DIR}/smoke/iop_irx_export_link_test.cpp)
    target_link_libraries(iop_irx_export_link_test PRIVATE iop_cpu)
    add_executable(iop_sysclib_memory_test ${R5900_TESTS_DIR}/smoke/iop_sysclib_memory_test.cpp)
    target_link_libraries(iop_sysclib_memory_test PRIVATE iop_cpu)
    add_executable(iop_sysclib_string_test ${R5900_TESTS_DIR}/smoke/iop_sysclib_string_test.cpp)
    target_link_libraries(iop_sysclib_string_test PRIVATE iop_cpu)
    add_executable(iop_sysclib_ctype_test ${R5900_TESTS_DIR}/smoke/iop_sysclib_ctype_test.cpp)
    target_link_libraries(iop_sysclib_ctype_test PRIVATE iop_cpu)
    add_executable(iop_kernel_hle_bridge_test ${R5900_TESTS_DIR}/smoke/iop_kernel_hle_bridge_test.cpp)
    target_link_libraries(iop_kernel_hle_bridge_test PRIVATE iop_cpu)
    add_executable(iop_scheduler_cache_test ${R5900_TESTS_DIR}/smoke/iop_scheduler_cache_test.cpp)
    target_link_libraries(iop_scheduler_cache_test PRIVATE iop_cpu)
    add_executable(iop_kernel_test ${R5900_TESTS_DIR}/smoke/iop_kernel_test.cpp)
    target_link_libraries(iop_kernel_test PRIVATE iop_cpu)
    add_executable(iop_sifman_bridge_test ${R5900_TESTS_DIR}/smoke/iop_sifman_bridge_test.cpp)
    target_link_libraries(iop_sifman_bridge_test PRIVATE iop_cpu ee_core)
    add_executable(iop_sif_dma_test ${R5900_TESTS_DIR}/smoke/iop_sif_dma_test.cpp)
    target_link_libraries(iop_sif_dma_test PRIVATE iop_cpu ee_core)
    add_executable(iop_sif1_bridge_test ${R5900_TESTS_DIR}/smoke/iop_sif1_bridge_test.cpp)
    target_link_libraries(iop_sif1_bridge_test PRIVATE iop_cpu ee_core)
    add_executable(iop_sifcmd_bridge_test ${R5900_TESTS_DIR}/smoke/iop_sifcmd_bridge_test.cpp)
    target_link_libraries(iop_sifcmd_bridge_test PRIVATE iop_cpu ee_core)
    add_executable(iop_disc_loader_test ${R5900_TESTS_DIR}/smoke/iop_disc_loader_test.cpp)
    target_link_libraries(iop_disc_loader_test PRIVATE iop_cpu)
    add_executable(iop_cdvd_test ${R5900_TESTS_DIR}/smoke/iop_cdvd_test.cpp)
    target_link_libraries(iop_cdvd_test PRIVATE iop_cpu)
    add_executable(iop_folder_sector_source_test ${R5900_TESTS_DIR}/smoke/iop_folder_sector_source_test.cpp)
    target_link_libraries(iop_folder_sector_source_test PRIVATE iop_cpu)
    add_executable(iop_cdvdman_bridge_test ${R5900_TESTS_DIR}/smoke/iop_cdvdman_bridge_test.cpp)
    target_link_libraries(iop_cdvdman_bridge_test PRIVATE iop_cpu ee_core)
    add_executable(iop_sif_rpc_bridge_test ${R5900_TESTS_DIR}/smoke/iop_sif_rpc_bridge_test.cpp)
    target_link_libraries(iop_sif_rpc_bridge_test PRIVATE iop_cpu ee_core)

    add_executable(ee_smoke_test
        ${R5900_TESTS_DIR}/smoke/smoke_test.cpp
        ${R5900_TESTS_DIR}/smoke/native_smoke.cpp
    )
    target_link_libraries(ee_smoke_test PRIVATE ee_core)

    # Build a native object for the reference/interpreter smoke harness. This is
    # deliberately not described as LLVM IR object emission: the actual LLVM text
    # path is verified separately by tools/verify_ir.py when llvmlite is available.
    add_library(ee_native_smoke_object OBJECT EXCLUDE_FROM_ALL
        ${R5900_TESTS_DIR}/smoke/native_smoke.cpp)
    # Use the configured C++ language mode and compiler driver for this legacy
    # object too, instead of a separate GNU-only compiler command.
    add_custom_command(
        OUTPUT ${PROJECT_BINARY_DIR}/recompiled/guest_fn_0x100000.obj
        COMMAND ${CMAKE_COMMAND} -E make_directory "${PROJECT_BINARY_DIR}/recompiled"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_OBJECTS:ee_native_smoke_object>
            "${PROJECT_BINARY_DIR}/recompiled/guest_fn_0x100000.obj"
        DEPENDS ee_native_smoke_object $<TARGET_OBJECTS:ee_native_smoke_object>
        COMMENT "Emitting native object for lifted guest function"
        VERBATIM
    )
    add_custom_target(ee_emit_obj DEPENDS
        ${PROJECT_BINARY_DIR}/recompiled/guest_fn_0x100000.obj
    )

    add_executable(ee_multi_test
        ${R5900_TESTS_DIR}/smoke/multi_function_test.cpp
    )
    target_link_libraries(ee_multi_test PRIVATE ee_core)

    # Function entry discovery, including conservative CFG constant propagation
    # for static JALR call targets.
    add_executable(ee_function_discovery_test
        ${R5900_TESTS_DIR}/smoke/function_discovery_test.cpp
    )
    target_link_libraries(ee_function_discovery_test PRIVATE ee_core)

    # Loader-specific fixture remains in the submodule when test sources
    # are supplied by the superproject.
    add_executable(ee_elf_symbol_stride_test
        "${PROJECT_SOURCE_DIR}/tests/elf/elf_symbol_stride_test.cpp")
    target_link_libraries(ee_elf_symbol_stride_test PRIVATE ee_core)

    # Host-side PC-based dispatcher regression tests.
    add_executable(ee_dispatcher_test ${R5900_TESTS_DIR}/smoke/dispatcher_test.cpp)
    target_link_libraries(ee_dispatcher_test PRIVATE ee_core)

    add_executable(ee_dispatch_interrupt_test ${R5900_TESTS_DIR}/smoke/ee_dispatch_interrupt_test.cpp)
    target_link_libraries(ee_dispatch_interrupt_test PRIVATE ee_core)
    add_executable(ee_cop0_write_test ${R5900_TESTS_DIR}/smoke/ee_cop0_write_test.cpp)
    target_link_libraries(ee_cop0_write_test PRIVATE ee_core)

    # VU0 transfer scheduler contract and architectural state regression tests.
    add_executable(ee_vu0_runtime_test ${R5900_TESTS_DIR}/smoke/vu0_runtime_test.cpp)
    target_link_libraries(ee_vu0_runtime_test PRIVATE ee_core)

    add_executable(ee_vu0_ialu_ir_fixture ${R5900_TESTS_DIR}/smoke/ee_vu0_ialu_ir_fixture.cpp)
    target_link_libraries(ee_vu0_ialu_ir_fixture PRIVATE ee_core ${CMAKE_DL_LIBS})

    # Authentic SDBZ US COP2 matrix macro and VU0 FMAC regression.
    add_executable(ee_fmac_approximation_test ${R5900_TESTS_DIR}/smoke/ee_fmac_approximation_test.cpp)
    target_link_libraries(ee_fmac_approximation_test PRIVATE ee_core)
    add_test(NAME ee_fmac_approximation COMMAND ee_fmac_approximation_test)

    add_executable(ee_vu0_macro_fmac_test ${R5900_TESTS_DIR}/smoke/vu0_macro_fmac_test.cpp)
    target_link_libraries(ee_vu0_macro_fmac_test PRIVATE ee_core)

    # Native-lowered VU0 indexed memory macros and fail-closed edge cases.
    add_executable(ee_vu0_indexed_macro_test ${R5900_TESTS_DIR}/smoke/ee_vu0_indexed_macro_test.cpp)
    target_link_libraries(ee_vu0_indexed_macro_test PRIVATE ee_core)

    add_executable(ee_vsync_flag_test ${R5900_TESTS_DIR}/smoke/ee_vsync_flag_test.cpp)
    target_link_libraries(ee_vsync_flag_test PRIVATE ee_core)

    # Cycle-driven GS field events, without a synthetic runtime VBlank producer.
    add_executable(ee_scanout_clock_test ${R5900_TESTS_DIR}/smoke/ee_scanout_clock_test.cpp)
    target_link_libraries(ee_scanout_clock_test PRIVATE ee_core)
    if(EXISTS "${R5900_TESTS_DIR}/smoke/ee_patch_vsync_test.cpp")
        add_executable(ee_patch_vsync_test ${R5900_TESTS_DIR}/smoke/ee_patch_vsync_test.cpp)
        target_include_directories(ee_patch_vsync_test PRIVATE ${PROJECT_SOURCE_DIR}/src/tools)
        target_link_libraries(ee_patch_vsync_test PRIVATE ee_core)
    endif()
    add_executable(ee_host_timer_deadline_test ${R5900_TESTS_DIR}/smoke/ee_host_timer_deadline_test.cpp)
    target_include_directories(ee_host_timer_deadline_test PRIVATE ${PROJECT_SOURCE_DIR}/src/tools)
    target_link_libraries(ee_host_timer_deadline_test PRIVATE ee_core)

    # Isolated, uncalibrated R5900 issue-timing probe; never drives GS events.
    add_executable(ee_issue_timing_probe_test ${R5900_TESTS_DIR}/smoke/ee_issue_timing_probe_test.cpp)
    target_link_libraries(ee_issue_timing_probe_test PRIVATE ee_core)
    add_executable(ee_runtime_profile_test ${R5900_TESTS_DIR}/smoke/ee_runtime_profile_test.cpp)
    add_executable(ee_iop_service_attribution_test ${R5900_TESTS_DIR}/smoke/ee_iop_service_attribution_test.cpp)
    target_link_libraries(ee_runtime_profile_test PRIVATE ee_core)

    add_executable(ee_cycle_scheduler_test ${R5900_TESTS_DIR}/smoke/ee_cycle_scheduler_test.cpp)
    target_link_libraries(ee_cycle_scheduler_test PRIVATE ee_core)

    add_executable(ee_issue_trace_replay_test ${R5900_TESTS_DIR}/smoke/ee_issue_trace_replay_test.cpp)
    target_link_libraries(ee_issue_trace_replay_test PRIVATE ee_core)

endif()
add_executable(ee_issue_trace_candidate src/tools/ee_issue_trace_candidate_main.cpp)
target_link_libraries(ee_issue_trace_candidate PRIVATE ee_core)

if(BUILD_TESTING)
    # Emit a deterministic per-pair VU0 trace from the in-tree candidate runtime.
    add_executable(ee_vu0_trace_candidate ${R5900_TESTS_DIR}/tools/vu0_trace_candidate.cpp)
    target_link_libraries(ee_vu0_trace_candidate PRIVATE ee_core)

    # Build the real runtime helper symbols into a loadable library so the LLVM
    # MCJIT regression can resolve the helper calls exactly as generated.
    add_library(ee_vu0_jit_helpers SHARED src/runtime/ee_vu0.cpp)
    set_target_properties(ee_vu0_jit_helpers PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)

    # Expose the same runtime COP0 side-effect helper to the emitted LLVM JIT
    # regression; this is real C++ guest state behavior, not a Python mock.
    add_library(ee_cop0_jit_helpers SHARED src/runtime/ee_exceptions.cpp)
    set_target_properties(ee_cop0_jit_helpers PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)

    add_executable(ee_vu0_transfer_ir_fixture
        ${R5900_TESTS_DIR}/smoke/vu0_transfer_ir_fixture.cpp
    )
    target_link_libraries(ee_vu0_transfer_ir_fixture PRIVATE ee_core)

    # Real decoded R5900 signed arithmetic and integer trap JIT fixture.
    add_executable(ee_checked_ir_fixture
        ${R5900_TESTS_DIR}/smoke/ee_checked_ir_fixture.cpp)
    target_link_libraries(ee_checked_ir_fixture PRIVATE ee_core)

    # Separate experimental strict native word ABI. Build a real helper
    # library for MCJIT, without changing ee_core PIC or retail native ABI.
    add_library(ee_strict_word_jit_helpers SHARED
        src/runtime/ee_strict_native_word.cpp
        src/runtime/ee_memory.cpp
        src/runtime/ee_ram_interpreter.cpp
        src/runtime/ee_exceptions.cpp
        ${R5900_TESTS_DIR}/smoke/ee_strict_word_jit_helpers.cpp)
    set_target_properties(ee_strict_word_jit_helpers PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
    target_link_libraries(ee_strict_word_jit_helpers PRIVATE Threads::Threads)
    add_executable(ee_strict_word_ir_fixture ${R5900_TESTS_DIR}/smoke/ee_strict_word_ir_fixture.cpp)
    target_link_libraries(ee_strict_word_ir_fixture PRIVATE ee_core)

    add_executable(ee_min_test
        ${R5900_TESTS_DIR}/smoke/min_test.cpp
    )
    target_link_libraries(ee_min_test PRIVATE ee_core)

endif()
# Full-game static recompiler: load an EE ELF, discover functions, build CFGs,
# lift every instruction, emit per-function LLVM IR text + coverage metadata.
if(EE_APPROXIMATE_FMAC_PRODUCT)
    target_compile_definitions(ee_core PUBLIC EE_APPROXIMATE_FMAC_PRODUCT=1)
    message(WARNING "Experimental FMAC approximation enabled: use fresh EE/VU IR and native generations")
endif()
if(EE_ARITHMETIC_POLICY STREQUAL "aggressive" OR EE_ARITHMETIC_POLICY STREQUAL "mixed-add" OR
   EE_ARITHMETIC_POLICY STREQUAL "estimate-x86-64" OR EE_ARITHMETIC_POLICY STREQUAL "native-efu")
    target_compile_definitions(ee_core PUBLIC EE_AGGRESSIVE_NATIVE_ARITHMETIC=1)
endif()
if(EE_ARITHMETIC_POLICY STREQUAL "mixed-add" OR EE_ARITHMETIC_POLICY STREQUAL "estimate-x86-64" OR EE_ARITHMETIC_POLICY STREQUAL "native-efu")
    target_compile_definitions(ee_core PUBLIC EE_MIXED_NATIVE_ADD=1)
endif()
if(EE_ARITHMETIC_POLICY STREQUAL "estimate-x86-64" OR EE_ARITHMETIC_POLICY STREQUAL "native-efu")
    string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" ee_estimate_processor)
    if(NOT ee_estimate_processor MATCHES "^(amd64|x86_64)$" OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR "estimate-x86-64 requires a 64-bit x86 target")
    endif()
    target_compile_definitions(ee_core PUBLIC EE_NATIVE_ESTIMATE_X86_64=1)
endif()
if(EE_ARITHMETIC_POLICY STREQUAL "native-efu")
    target_compile_definitions(ee_core PUBLIC EE_NATIVE_EFU=1)
endif()
add_executable(ee_recomp
    src/tools/ee_recomp_main.cpp
    src/ee/ee_recomp.cpp
)
target_link_libraries(ee_recomp PRIVATE ee_core)

add_executable(ee_discovery_audit src/tools/ee_discovery_audit.cpp)
target_link_libraries(ee_discovery_audit PRIVATE ee_core)

# Standalone captured VU1 microprogram LLVM translator.
add_executable(vu1_recomp src/tools/vu1_recomp_main.cpp)
target_link_libraries(vu1_recomp PRIVATE ee_core)

# Ahead-of-time IRX (IOP R3000A) to LLVM IR translator.
add_library(iop_ir_lifter STATIC src/iop/iop_ir_lifter.cpp)
target_link_libraries(iop_ir_lifter PUBLIC mips_ir_lifter)

add_executable(iop_recomp src/tools/iop_recomp_main.cpp)
target_link_libraries(iop_recomp PRIVATE iop_cpu iop_ir_lifter)
if(BUILD_TESTING)
    add_executable(iop_aot_test
        ${R5900_TESTS_DIR}/smoke/iop_aot_test.cpp
    )
    target_link_libraries(iop_aot_test PRIVATE iop_cpu iop_ir_lifter)
    add_test(NAME iop_aot COMMAND iop_aot_test ${PROJECT_BINARY_DIR}/iop-aot-test)

    # Standalone host for translated EE functions and optional, explicit
    # IOP IRX execution at SIF polling rendezvous points.
    add_executable(ee_gs_worker_test ${R5900_TESTS_DIR}/smoke/ee_gs_worker_test.cpp)
    target_link_libraries(ee_gs_worker_test PRIVATE ee_core)

    add_executable(ee_hot_loop_diagnostics_test ${R5900_TESTS_DIR}/smoke/ee_hot_loop_diagnostics_test.cpp)
    add_test(NAME ee_hot_loop_diagnostics COMMAND ee_hot_loop_diagnostics_test)

    # Standalone terminal transfer evidence; the parent owns its own test tree.
    if(EXISTS "${R5900_TESTS_DIR}/smoke/ee_terminal_transfer_feedback_test.cpp")
        add_executable(ee_terminal_transfer_feedback_test
            ${R5900_TESTS_DIR}/smoke/ee_terminal_transfer_feedback_test.cpp)
        target_include_directories(ee_terminal_transfer_feedback_test PRIVATE
            ${PROJECT_SOURCE_DIR}/src/runtime)
        add_test(NAME ee_terminal_transfer_feedback COMMAND ee_terminal_transfer_feedback_test)
    endif()
    if(EXISTS "${R5900_TESTS_DIR}/smoke/ee_isolated_replay_probe_test.cpp")
        add_executable(ee_isolated_replay_probe_test
            ${R5900_TESTS_DIR}/smoke/ee_isolated_replay_probe_test.cpp)
        target_link_libraries(ee_isolated_replay_probe_test PRIVATE ee_core)
        add_test(NAME ee_isolated_replay_probe COMMAND ee_isolated_replay_probe_test
            "${PROJECT_BINARY_DIR}/ee-isolated-replay-test")
    endif()
    add_test(NAME ee_gs_worker COMMAND ee_gs_worker_test)

    # Pure host watchdog gate: no guest IR, EE runtime or GPU dependency.
    add_executable(ee_host_loop_yield_budget_test
        ${R5900_TESTS_DIR}/smoke/ee_host_loop_yield_budget_test.cpp)
    target_include_directories(ee_host_loop_yield_budget_test PRIVATE
        ${PROJECT_SOURCE_DIR}/src/tools)
    add_test(NAME ee_host_loop_yield_budget COMMAND ee_host_loop_yield_budget_test)

    # Idle-loop skip eligibility and next-iteration prediction (host only).
    add_executable(ee_idle_loop_skip_test
        ${R5900_TESTS_DIR}/smoke/ee_idle_loop_skip_test.cpp)
    target_include_directories(ee_idle_loop_skip_test PRIVATE
        ${PROJECT_SOURCE_DIR}/src/tools)
    add_test(NAME ee_idle_loop_skip COMMAND ee_idle_loop_skip_test)

    # PS2_PAD0_SCRIPT controller-input script parsing (host only).
    add_executable(ee_pad_script_test ${R5900_TESTS_DIR}/smoke/ee_pad_script_test.cpp)
    target_include_directories(ee_pad_script_test PRIVATE ${PROJECT_SOURCE_DIR}/src/tools)
    add_test(NAME ee_pad_script COMMAND ee_pad_script_test)

    # Regression for Windows CRLF cache-miss replies: tests the same native parser
    # used by ee_game_runner with no game binaries or Python/Tk dependency.
    add_executable(ee_hot_expand_protocol_test
        ${R5900_TESTS_DIR}/smoke/ee_hot_expand_protocol_test.cpp)
    target_include_directories(ee_hot_expand_protocol_test PRIVATE
        ${PROJECT_SOURCE_DIR}/src/tools)
    add_test(NAME ee_hot_expand_protocol COMMAND ee_hot_expand_protocol_test)

    # Exercise the optional loader/export ABI without an LLVM SDK or game.
    add_library(ee_orc_training_mock SHARED ${R5900_TESTS_DIR}/smoke/ee_orc_training_mock.cpp)
    add_executable(ee_orc_training_export_test ${R5900_TESTS_DIR}/smoke/ee_orc_training_export_test.cpp)
    target_include_directories(ee_orc_training_export_test PRIVATE ${PROJECT_SOURCE_DIR}/src/tools)
    target_link_libraries(ee_orc_training_export_test PRIVATE ee_core iop_cpu ${CMAKE_DL_LIBS})
    add_dependencies(ee_orc_training_export_test ee_orc_training_mock)
    add_test(NAME ee_orc_training_export COMMAND ee_orc_training_export_test $<TARGET_FILE:ee_orc_training_mock>)

    add_executable(ee_kernel_thread_status_test
        ${R5900_TESTS_DIR}/smoke/ee_kernel_thread_status_test.cpp)
    target_include_directories(ee_kernel_thread_status_test PRIVATE
        ${PROJECT_SOURCE_DIR}/src/tools)
    add_test(NAME ee_kernel_thread_status COMMAND ee_kernel_thread_status_test)

    add_executable(ee_irq_syscall_services_test
        ${R5900_TESTS_DIR}/smoke/ee_irq_syscall_services_test.cpp)
    target_include_directories(ee_irq_syscall_services_test PRIVATE
        ${PROJECT_SOURCE_DIR}/src/tools)
    add_test(NAME ee_irq_syscall_services COMMAND ee_irq_syscall_services_test)

    add_executable(ee_isa_inventory_test ${R5900_TESTS_DIR}/smoke/ee_isa_inventory_test.cpp)
    target_link_libraries(ee_isa_inventory_test PRIVATE ee_core)
    add_test(NAME ee_isa_inventory COMMAND ee_isa_inventory_test)
    add_executable(ee_pcsx2_timing_test ${R5900_TESTS_DIR}/smoke/ee_pcsx2_timing_test.cpp)
    target_link_libraries(ee_pcsx2_timing_test PRIVATE ee_core)
    add_test(NAME ee_pcsx2_timing COMMAND ee_pcsx2_timing_test)

    add_executable(ee_reached_isa_inventory_test
        ${R5900_TESTS_DIR}/smoke/ee_reached_isa_inventory_test.cpp)
    target_link_libraries(ee_reached_isa_inventory_test PRIVATE ee_core)
    add_test(NAME ee_reached_isa_inventory COMMAND ee_reached_isa_inventory_test)
endif()

# Standalone replay of admitted EE invocation snapshots, with no device bus.
add_executable(ee_offline_replay src/tools/ee_offline_replay_main.cpp)
target_link_libraries(ee_offline_replay PRIVATE ee_core ${CMAKE_DL_LIBS})
add_executable(ee_game_runner
    src/tools/ee_game_runner_main.cpp
    src/tools/ee_runner_report.cpp
    src/tools/ee_runner_iop_diagnostics.cpp
    src/tools/ee_runner_gs_capture.cpp
    src/tools/ee_runner_boot_image.cpp)
target_link_libraries(ee_game_runner PRIVATE ee_core iop_cpu ${CMAKE_DL_LIBS})

# Host compiler experiment only. Guest AOT inputs remain external native
# objects, and the generated EE DLL is built by the separate IR pipeline.
option(EE_HOST_RUNTIME_IPO "Enable Release IPO for the EE/IOP host runtime and runner" OFF)
if(EE_HOST_RUNTIME_IPO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT ee_host_ipo_supported OUTPUT ee_host_ipo_error LANGUAGES CXX)
    if(NOT ee_host_ipo_supported)
        message(FATAL_ERROR "Host runtime IPO unavailable: ${ee_host_ipo_error}")
    endif()
    set_property(TARGET ee_core iop_cpu ee_game_runner
        PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
    message(STATUS "Host runtime IPO: ee_core iop_cpu ee_game_runner (Release)")
endif()

# Optional host-only instrumentation PGO, layered over Release IPO.
# No flags are applied to external guest objects or the separate EE DLL.
set(EE_HOST_RUNTIME_PGO "OFF" CACHE STRING "Host PGO mode: OFF, GENERATE or USE")
set_property(CACHE EE_HOST_RUNTIME_PGO PROPERTY STRINGS OFF GENERATE USE)
set(EE_HOST_RUNTIME_PGO_DATA "" CACHE FILEPATH "Merged host Clang instrumentation profile")
if(NOT EE_HOST_RUNTIME_PGO STREQUAL "OFF")
    if(NOT EE_HOST_RUNTIME_IPO OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
       OR NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
        message(FATAL_ERROR "Host PGO requires Clang GNU-style driver and host IPO")
    endif()
    if(EE_HOST_RUNTIME_PGO STREQUAL "GENERATE")
        foreach(target ee_core iop_cpu ee_game_runner)
            target_compile_options(${target} PRIVATE
                "$<$<CONFIG:Release>:-fprofile-instr-generate;-fprofile-update=atomic>")
        endforeach()
        foreach(target ee_core iop_cpu)
            target_link_options(${target} INTERFACE "$<$<CONFIG:Release>:-fprofile-instr-generate>")
        endforeach()
        target_link_options(ee_game_runner PRIVATE "$<$<CONFIG:Release>:-fprofile-instr-generate>")
    elseif(EE_HOST_RUNTIME_PGO STREQUAL "USE")
        if(NOT IS_ABSOLUTE "${EE_HOST_RUNTIME_PGO_DATA}" OR NOT EXISTS "${EE_HOST_RUNTIME_PGO_DATA}")
            message(FATAL_ERROR "Host PGO requires an existing absolute merged profile path")
        endif()
        foreach(target ee_core iop_cpu ee_game_runner)
            target_compile_options(${target} PRIVATE
                "$<$<CONFIG:Release>:-fprofile-instr-use=${EE_HOST_RUNTIME_PGO_DATA};-Werror=profile-instr-out-of-date>")
        endforeach()
        # Some archive members are never pulled into the instrumented retail
        # runner. They can have no profile records at all. Keep the warning
        # visible, but do not fail these library builds merely for missing
        # coverage. Keep stale-profile diagnostics and other warnings fatal.
        foreach(target ee_core iop_cpu)
            target_compile_options(${target} PRIVATE
                "$<$<CONFIG:Release>:-Wno-error=profile-instr-unprofiled>")
        endforeach()
        target_compile_options(ee_game_runner PRIVATE
            "$<$<CONFIG:Release>:-Werror=profile-instr-unprofiled>")
    else()
        message(FATAL_ERROR "Invalid EE_HOST_RUNTIME_PGO mode")
    endif()
    message(STATUS "Host runtime PGO: ${EE_HOST_RUNTIME_PGO} (Release)")
endif()

set(EE_VU1_AOT_STATIC_MANIFEST "" CACHE FILEPATH
    "Static VU1 manifest selected for the current ELF by the parent launcher")
set(ee_vu1_aot_manifest "${EE_VU1_AOT_STATIC_MANIFEST}")
if(ee_vu1_aot_manifest)
    include("${PROJECT_SOURCE_DIR}/cmake/StaticVu1.cmake")
    ee_stage_static_vu1("${ee_vu1_aot_manifest}")
    ee_attach_static_vu1(ee_game_runner)
    target_compile_definitions(ee_game_runner PRIVATE EE_VU1_AOT_STATIC
        "EE_VU1_STATIC_IDENTITY=\"${vu1_static_identity}\"")
endif()

# Fetch raylib once, also for headless builds. SOURCE_SUBDIR prevents
# configuring its graphics/GLFW dependencies until the window is requested.
include(FetchContent)
FetchContent_Declare(raylib
    GIT_REPOSITORY https://github.com/raysan5/raylib.git
    GIT_TAG c1ab645ca298a2801097931d1079b10ff7eb9df8
    GIT_CONFIG core.autocrlf=false
    SOURCE_SUBDIR ee_source_only)
FetchContent_MakeAvailable(raylib)
mips_add_pcm_output("${raylib_SOURCE_DIR}" "${raylib_BINARY_DIR}/ee_raudio")
target_sources(ee_game_runner PRIVATE src/runtime/ee_host_audio.cpp)
target_link_libraries(ee_game_runner PRIVATE mips_pcm_output)

if(BUILD_TESTING)
    add_executable(ee_pcm_queue_test ${R5900_TESTS_DIR}/smoke/ee_pcm_queue_test.cpp)
    target_link_libraries(ee_pcm_queue_test PRIVATE mips_pcm_output Threads::Threads)
    add_test(NAME ee_pcm_queue COMMAND ee_pcm_queue_test)

    add_executable(ee_frame_pacer_test ${R5900_TESTS_DIR}/smoke/ee_frame_pacer_test.cpp)
    target_include_directories(ee_frame_pacer_test PRIVATE ${PROJECT_SOURCE_DIR}/src/tools)
    target_link_libraries(ee_frame_pacer_test PRIVATE Threads::Threads)
    add_test(NAME ee_frame_pacer COMMAND ee_frame_pacer_test)
endif()

# Original native WebGPU compute renderer, extracted from ps2-web-recomp:SDBZ.
# No Emscripten, browser host, game code, or SDL; headless builds unchanged.
option(EE_ENABLE_WEBGPU "Enable native wgpu-native GS rendering" OFF)
option(EE_ENABLE_RAYLIB_WINDOW "Use raylib window with native WebGPU GS presentation (Windows)" OFF)
if(EE_ENABLE_RAYLIB_WINDOW AND NOT EE_ENABLE_WEBGPU)
    message(FATAL_ERROR "EE_ENABLE_RAYLIB_WINDOW requires EE_ENABLE_WEBGPU=ON")
endif()
if(EE_ENABLE_RAYLIB_WINDOW AND NOT WIN32)
    message(FATAL_ERROR "The raylib WebGPU window currently supports Win32 only")
endif()
# Keep the SDK under the CMake build tree, never in the source checkout.
# The usual Windows launcher uses build/_deps/wgpu-native.
set(EE_WEBGPU_ROOT "${PROJECT_BINARY_DIR}/_deps/wgpu-native" CACHE PATH
    "wgpu-native SDK root (include/ and lib/); defaults to build/_deps")
# Migrate the old empty cached default without overriding a custom SDK root.
if("${EE_WEBGPU_ROOT}" STREQUAL "")
    set(EE_WEBGPU_ROOT "${PROJECT_BINARY_DIR}/_deps/wgpu-native"
        CACHE PATH "wgpu-native SDK root (include/ and lib/)" FORCE)
endif()
if(EE_ENABLE_WEBGPU)
    if(WIN32)
        # Provision the pinned SDK without requiring Python, including for
        # clean standalone configurations.
        include("${PROJECT_SOURCE_DIR}/cmake/WgpuNative.cmake")
        ee_ensure_wgpu_native("${EE_WEBGPU_ROOT}")
    endif()
    # Do not reuse cached paths from a previous SDK root (e.g. third_party).
    # All three dependencies must come from the selected build/_deps tree.
    unset(EE_WEBGPU_INCLUDE_DIR CACHE)
    unset(EE_WGPU_EXTRAS_INCLUDE_DIR CACHE)
    unset(EE_WGPU_NATIVE_LIBRARY CACHE)
    unset(EE_WGPU_NATIVE_DLL CACHE)
    find_path(EE_WEBGPU_INCLUDE_DIR NAMES webgpu/webgpu.h
        HINTS "${EE_WEBGPU_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
    find_path(EE_WGPU_EXTRAS_INCLUDE_DIR NAMES webgpu/wgpu.h
        HINTS "${EE_WEBGPU_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
    find_library(EE_WGPU_NATIVE_LIBRARY NAMES wgpu_native
        HINTS "${EE_WEBGPU_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
    set(EE_NATIVE_WGSL_ROOT
        "${PROJECT_SOURCE_DIR}/src/runtime/ps2_webgpu/gs/gpu")
    foreach(shader IN ITEMS gs blit)
        set(out "${CMAKE_CURRENT_BINARY_DIR}/ee_webgpu_${shader}_wgsl.cpp")
        set(path "${EE_NATIVE_WGSL_ROOT}/${shader}.wgsl")
        if(shader STREQUAL "gs")
            set(symbol "kGsShader")
        else()
            set(symbol "kBlitShader")
        endif()
        add_custom_command(OUTPUT "${out}"
            COMMAND "${CMAKE_COMMAND}"
                "-DSRC=${path}" "-DOUT=${out}" "-DNAME=${symbol}"
                -P "${PROJECT_SOURCE_DIR}/cmake/embed_native_wgsl.cmake"
            DEPENDS "${path}" "${PROJECT_SOURCE_DIR}/cmake/embed_native_wgsl.cmake"
            VERBATIM)
        list(APPEND EE_NATIVE_WGSL_SOURCES "${out}")
    endforeach()
    add_library(ee_webgpu_native STATIC
        src/runtime/ps2_webgpu/gs/gpu/gpu.cpp
        src/runtime/ps2_webgpu/gs/swizzle.cpp
        src/runtime/ee_webgpu_bridge.cpp
        ${EE_NATIVE_WGSL_SOURCES})
    target_compile_features(ee_webgpu_native PRIVATE cxx_std_20)
    target_include_directories(ee_webgpu_native PRIVATE
        "${EE_WEBGPU_INCLUDE_DIR}"
        "${EE_WGPU_EXTRAS_INCLUDE_DIR}"
        "${PROJECT_SOURCE_DIR}/src/runtime")
    target_link_libraries(ee_webgpu_native PUBLIC "${EE_WGPU_NATIVE_LIBRARY}" Threads::Threads)
    if(WIN32)
        # The pinned MSVC wgpu-native SDK includes Rust std objects in
        # wgpu_native.lib. clang++/lld-link does not infer their Windows
        # system imports from Rust link metadata; link the required SDK
        # providers explicitly and propagate them to runner/smoke targets.
        # ws2_32: getaddrinfo, WSA*; ntdll: NtReadFile/NtOpenFile;
        # userenv: GetUserProfileDirectoryW.
        target_link_libraries(ee_webgpu_native PUBLIC
            ws2_32 ntdll userenv)
    endif()
    if(UNIX AND NOT APPLE)
        target_link_libraries(ee_webgpu_native PUBLIC ${CMAKE_DL_LIBS} pthread m)
    endif()
    target_compile_definitions(ee_game_runner PRIVATE EE_ENABLE_WEBGPU=1)
    target_link_libraries(ee_game_runner PRIVATE ee_webgpu_native)
    if(EE_ENABLE_RAYLIB_WINDOW)
        mips_add_win32_window("${raylib_SOURCE_DIR}" "${raylib_BINARY_DIR}")
        target_sources(ee_game_runner PRIVATE src/runtime/ee_raylib_window.cpp)
        target_compile_definitions(ee_game_runner PRIVATE EE_ENABLE_RAYLIB_WINDOW=1)
        target_link_libraries(ee_game_runner PRIVATE mips_win32_window)
    endif()
    if(WIN32)
        find_file(EE_WGPU_NATIVE_DLL NAMES wgpu_native.dll
            HINTS "${EE_WEBGPU_ROOT}/lib" "${EE_WEBGPU_ROOT}/bin")
        if(EE_WGPU_NATIVE_DLL)
            add_custom_command(TARGET ee_game_runner POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "${EE_WGPU_NATIVE_DLL}" "$<TARGET_FILE_DIR:ee_game_runner>"
                VERBATIM)
        endif()
    endif()
endif()

if(WIN32)
    # The native runner holds its large EE/IOP diagnostic state in a
    # monolithic main() frame. Both MSVC and clang++/lld-link need an
    # explicit 8 MiB stack reserve, not the default 1 MiB PE reserve.
    # if(MSVC) misses clang++ with GNU-style driver flags on Windows.
    # LINKER: forwards the identical /STACK value for both drivers.
    target_link_options(ee_game_runner PRIVATE "LINKER:/STACK:8388608")
endif()

if(BUILD_TESTING)
    add_executable(ee_ram_interpreter_test ${R5900_TESTS_DIR}/smoke/ee_ram_interpreter_test.cpp)
    target_link_libraries(ee_ram_interpreter_test PRIVATE ee_core)
    add_executable(ee_scalar_constant_test ${R5900_TESTS_DIR}/smoke/ee_scalar_constant_test.cpp)
    target_link_libraries(ee_scalar_constant_test PRIVATE ee_core)
    target_include_directories(ee_scalar_constant_test PRIVATE ${PROJECT_SOURCE_DIR}/src/architecture)
endif()
add_executable(ee_rom0_fetch_probe src/tools/ee_rom0_fetch_probe_main.cpp)
target_link_libraries(ee_rom0_fetch_probe PRIVATE ee_core)
if(BUILD_TESTING)
    add_executable(ee_ram_tlb_test ${R5900_TESTS_DIR}/smoke/ee_ram_tlb_test.cpp)
    target_link_libraries(ee_ram_tlb_test PRIVATE iop_cpu ee_core)
endif()
add_executable(ee_iop_rom0_diagnostic src/tools/ee_iop_rom0_diagnostic_main.cpp)
target_link_libraries(ee_iop_rom0_diagnostic PRIVATE iop_cpu ee_core)

if(BUILD_TESTING)
    if(EXISTS "${R5900_TESTS_DIR}/smoke/ee_runner_gs_capture_test.cpp")
        # PPM serialization is independent of WebGPU, including in GPU-enabled builds.
        add_executable(ee_runner_gs_capture_test
            ${R5900_TESTS_DIR}/smoke/ee_runner_gs_capture_test.cpp
            src/tools/ee_runner_gs_capture.cpp)
        target_include_directories(ee_runner_gs_capture_test PRIVATE src/tools)
        add_test(NAME ee_runner_gs_capture COMMAND ee_runner_gs_capture_test
            "${PROJECT_BINARY_DIR}/ee-runner-gs-capture-test.ppm")
    endif()

    add_executable(ee_memory_alias_test ${R5900_TESTS_DIR}/smoke/ee_memory_alias_test.cpp)
    target_link_libraries(ee_memory_alias_test PRIVATE ee_core)

    add_executable(ee_physical_bus_test ${R5900_TESTS_DIR}/smoke/ee_physical_bus_test.cpp)
    target_link_libraries(ee_physical_bus_test PRIVATE ee_core)

    add_executable(ee_intc_test ${R5900_TESTS_DIR}/smoke/ee_intc_test.cpp)
    target_link_libraries(ee_intc_test PRIVATE ee_core)

    add_executable(ee_dmac_gif_observer_test ${R5900_TESTS_DIR}/smoke/ee_dmac_gif_observer_test.cpp)
    target_link_libraries(ee_dmac_gif_observer_test PRIVATE ee_core)
    add_test(NAME ee_dmac_gif_observer COMMAND ee_dmac_gif_observer_test)

    add_executable(ee_dmac_test ${R5900_TESTS_DIR}/smoke/ee_dmac_test.cpp)
    target_link_libraries(ee_dmac_test PRIVATE ee_core)
    add_executable(ee_ipu_test ${R5900_TESTS_DIR}/smoke/ee_ipu_test.cpp)
    target_link_libraries(ee_ipu_test PRIVATE ee_core)

    add_executable(ee_spr_dma_test ${R5900_TESTS_DIR}/smoke/ee_spr_dma_test.cpp)
    target_link_libraries(ee_spr_dma_test PRIVATE ee_core)

    add_executable(ee_fromspr_chain_test ${R5900_TESTS_DIR}/smoke/ee_fromspr_chain_test.cpp)
    target_link_libraries(ee_fromspr_chain_test PRIVATE ee_core)

    add_executable(ee_spr_interleave_test ${R5900_TESTS_DIR}/smoke/ee_spr_interleave_test.cpp)
    target_link_libraries(ee_spr_interleave_test PRIVATE ee_core)

    add_executable(ee_tospr_chain_test ${R5900_TESTS_DIR}/smoke/ee_tospr_chain_test.cpp)
    target_link_libraries(ee_tospr_chain_test PRIVATE ee_core)

    add_executable(ee_device_dma_test ${R5900_TESTS_DIR}/smoke/ee_device_dma_test.cpp)
    target_link_libraries(ee_device_dma_test PRIVATE ee_core)

    add_executable(ee_gif_path3_test ${R5900_TESTS_DIR}/smoke/ee_gif_path3_test.cpp)
    target_link_libraries(ee_gif_path3_test PRIVATE ee_core)

    add_executable(ee_vif1_chain_test ${R5900_TESTS_DIR}/smoke/ee_vif1_chain_test.cpp)
    target_link_libraries(ee_vif1_chain_test PRIVATE ee_core)
    add_test(NAME ee_vif1_chain COMMAND ee_vif1_chain_test)

    add_executable(ee_vif1_device_test ${R5900_TESTS_DIR}/smoke/ee_vif1_device_test.cpp)
    target_link_libraries(ee_vif1_device_test PRIVATE ee_core)
    add_test(NAME ee_vif1_device COMMAND ee_vif1_device_test)

    add_executable(ee_vu1_pipeline_test ${R5900_TESTS_DIR}/smoke/ee_vu1_pipeline_test.cpp)
    target_link_libraries(ee_vu1_pipeline_test PRIVATE ee_core)
    add_test(NAME ee_vu1_pipeline COMMAND ee_vu1_pipeline_test)
endif()

# Standalone diagnostic: build explicitly; known console differences are not CTest failures.
add_executable(ee_vu1_efu_probe EXCLUDE_FROM_ALL src/tools/ee_vu1_efu_probe.cpp)
target_link_libraries(ee_vu1_efu_probe PRIVATE ee_core)

if(BUILD_TESTING)
    add_executable(ee_vu1_worker_test ${R5900_TESTS_DIR}/smoke/ee_vu1_worker_test.cpp)
    target_link_libraries(ee_vu1_worker_test PRIVATE ee_core)
    add_test(NAME ee_vu1_worker COMMAND ee_vu1_worker_test)

    add_executable(ee_vu1_ir_fixture ${R5900_TESTS_DIR}/smoke/ee_vu1_ir_fixture.cpp)
    target_link_libraries(ee_vu1_ir_fixture PRIVATE ee_core)
    add_test(NAME ee_vu1_ir_rejection COMMAND ee_vu1_ir_fixture)

    add_executable(ee_vu1_aot_fixture ${R5900_TESTS_DIR}/smoke/ee_vu1_aot_fixture.cpp)
    target_link_libraries(ee_vu1_aot_fixture PRIVATE ee_core)
    if(ee_vu1_aot_manifest)
        ee_attach_static_vu1(ee_vu1_aot_fixture)
        target_compile_definitions(ee_vu1_aot_fixture PRIVATE LLVM_TO_C_VU1_STATIC_TEST)
    endif()

    add_executable(ee_sdbz_dma_wait_probe_test ${R5900_TESTS_DIR}/smoke/ee_sdbz_dma_wait_probe_test.cpp)
    target_link_libraries(ee_sdbz_dma_wait_probe_test PRIVATE ee_core)
    add_test(NAME ee_sdbz_dma_wait_probe COMMAND ee_sdbz_dma_wait_probe_test)

    add_executable(ee_sdbz_pad_return_probe_test ${R5900_TESTS_DIR}/smoke/ee_sdbz_pad_return_probe_test.cpp)
    target_link_libraries(ee_sdbz_pad_return_probe_test PRIVATE ee_core)
    add_test(NAME ee_sdbz_pad_return_probe COMMAND ee_sdbz_pad_return_probe_test)

    add_executable(ee_gs_gif_diagnostics_test ${R5900_TESTS_DIR}/smoke/ee_gs_gif_diagnostics_test.cpp)
    target_link_libraries(ee_gs_gif_diagnostics_test PRIVATE ee_core)
    add_test(NAME ee_gs_gif_diagnostics COMMAND ee_gs_gif_diagnostics_test)

    add_executable(ee_gs_presentation_probe_test
        ${R5900_TESTS_DIR}/smoke/ee_gs_presentation_probe_test.cpp)
    target_link_libraries(ee_gs_presentation_probe_test PRIVATE ee_core)
    add_test(NAME ee_gs_presentation_probe COMMAND ee_gs_presentation_probe_test)

    add_executable(ee_gs_state_test ${R5900_TESTS_DIR}/smoke/ee_gs_state_test.cpp)
    target_link_libraries(ee_gs_state_test PRIVATE ee_core)

    # Compile the native GS event bridge with a fake GPU for CI,
    # without an adapter or wgpu-native.
    add_executable(ee_webgpu_bridge_test
        ${R5900_TESTS_DIR}/smoke/ee_webgpu_bridge_test.cpp
        src/runtime/ee_webgpu_bridge.cpp)
    target_link_libraries(ee_webgpu_bridge_test PRIVATE ee_core)

    add_executable(ee_gs_display_test ${R5900_TESTS_DIR}/smoke/ee_gs_display_test.cpp)
    target_link_libraries(ee_gs_display_test PRIVATE ee_core)

    add_executable(ee_gs_vram_test ${R5900_TESTS_DIR}/smoke/ee_gs_vram_test.cpp)
    target_link_libraries(ee_gs_vram_test PRIVATE ee_core)

    add_executable(ee_gs_psmct24_test ${R5900_TESTS_DIR}/smoke/ee_gs_psmct24_test.cpp)
    target_link_libraries(ee_gs_psmct24_test PRIVATE ee_core)

    add_executable(ee_gs_psmct16_test ${R5900_TESTS_DIR}/smoke/ee_gs_psmct16_test.cpp)
    target_link_libraries(ee_gs_psmct16_test PRIVATE ee_core)

    add_executable(ee_gs_psmct16s_test ${R5900_TESTS_DIR}/smoke/ee_gs_psmct16s_test.cpp)
    target_link_libraries(ee_gs_psmct16s_test PRIVATE ee_core)

    add_executable(ee_gs_psmt8_test ${R5900_TESTS_DIR}/smoke/ee_gs_psmt8_test.cpp)
    target_link_libraries(ee_gs_psmt8_test PRIVATE ee_core)

    add_executable(ee_gs_psmt4_test ${R5900_TESTS_DIR}/smoke/ee_gs_psmt4_test.cpp)
    target_link_libraries(ee_gs_psmt4_test PRIVATE ee_core)

    add_executable(ee_gs_clut_test ${R5900_TESTS_DIR}/smoke/ee_gs_clut_test.cpp)
    target_link_libraries(ee_gs_clut_test PRIVATE ee_core)

    add_executable(ee_gs_psmt_high_test ${R5900_TESTS_DIR}/smoke/ee_gs_psmt_high_test.cpp)
    target_link_libraries(ee_gs_psmt_high_test PRIVATE ee_core)

    add_executable(ee_gs_depth_test ${R5900_TESTS_DIR}/smoke/ee_gs_depth_test.cpp)
    target_link_libraries(ee_gs_depth_test PRIVATE ee_core)

    add_executable(ee_gs_local_copy_test ${R5900_TESTS_DIR}/smoke/ee_gs_local_copy_test.cpp)
    target_link_libraries(ee_gs_local_copy_test PRIVATE ee_core)

    add_executable(ee_gs_download_test ${R5900_TESTS_DIR}/smoke/ee_gs_download_test.cpp)
    target_link_libraries(ee_gs_download_test PRIVATE ee_core)

    add_executable(ee_gs_download_dma_test ${R5900_TESTS_DIR}/smoke/ee_gs_download_dma_test.cpp)
    target_link_libraries(ee_gs_download_dma_test PRIVATE ee_core)

    add_executable(ee_gs_hwreg_test ${R5900_TESTS_DIR}/smoke/ee_gs_hwreg_test.cpp)
    target_link_libraries(ee_gs_hwreg_test PRIVATE ee_core)

    add_executable(ee_gs_hwreg_gif_dma_test ${R5900_TESTS_DIR}/smoke/ee_gs_hwreg_gif_dma_test.cpp)
    target_link_libraries(ee_gs_hwreg_gif_dma_test PRIVATE ee_core)

    add_executable(ee_scratchpad_test ${R5900_TESTS_DIR}/smoke/ee_scratchpad_test.cpp)
    target_link_libraries(ee_scratchpad_test PRIVATE ee_core)

    add_executable(ee_vu0_memory_map_test ${R5900_TESTS_DIR}/smoke/ee_vu0_memory_map_test.cpp)
    target_link_libraries(ee_vu0_memory_map_test PRIVATE ee_core)

    add_executable(ee_unaligned_memory_test ${R5900_TESTS_DIR}/smoke/ee_unaligned_memory_test.cpp)
    target_link_libraries(ee_unaligned_memory_test PRIVATE ee_core)

    # Decoder regression test (MMI classification, VALID/UNSUPPORTED contract).
    add_executable(ee_decoder_test ${R5900_TESTS_DIR}/decoder/decoder_test.cpp)
    target_link_libraries(ee_decoder_test PRIVATE ee_core)

    # Emit a real LLVM module for a JIT-backed runtime test of HI1/LO1 transfers
    # and the four supported MMI logical operations. llvmlite is optional so the
    # core C++ build remains usable without the Python LLVM binding.
    add_executable(ee_mmi_ir_fixture ${R5900_TESTS_DIR}/smoke/mmi_ir_fixture.cpp)
    target_link_libraries(ee_mmi_ir_fixture PRIVATE ee_core)
    # Focused decoded MMI0, packed shifts and PLZCW JIT fixture.
    add_executable(ee_mmi0_extended_ir_fixture
        ${R5900_TESTS_DIR}/smoke/mmi0_extended_ir_fixture.cpp)
    target_link_libraries(ee_mmi0_extended_ir_fixture PRIVATE ee_core)

    # Exact five-mode PMFHL and partial-word PMTHL HI/LO register transfers.
    add_executable(ee_mmi_hilo_ir_fixture
        ${R5900_TESTS_DIR}/smoke/mmi_hilo_ir_fixture.cpp)
    target_link_libraries(ee_mmi_hilo_ir_fixture PRIVATE ee_core)

    # Exact MMI2/MMI3 full HI/LO moves, PMULTW/UW and PDIVW/UW.
    add_executable(ee_mmi_word_ir_fixture
        ${R5900_TESTS_DIR}/smoke/mmi_word_ir_fixture.cpp)
    target_link_libraries(ee_mmi_word_ir_fixture PRIVATE ee_core)

    # Dedicated JIT runtime coverage for the EE's second divide pipeline.
    add_executable(ee_div1_ir_fixture ${R5900_TESTS_DIR}/smoke/div1_ir_fixture.cpp)
    target_link_libraries(ee_div1_ir_fixture PRIVATE ee_core)

    # Dedicated JIT runtime coverage for exactly lowered MMI1 packed operations.
    add_executable(ee_mmi1_ir_fixture ${R5900_TESTS_DIR}/smoke/mmi1_ir_fixture.cpp)
    target_link_libraries(ee_mmi1_ir_fixture PRIVATE ee_core)

    add_executable(ee_mmi_ops_test ${R5900_TESTS_DIR}/smoke/mmi_ops_test.cpp)
    target_link_libraries(ee_mmi_ops_test PRIVATE ee_core)

    # JIT regressions for JAL/JALR/JR dispatch, link timing, and architectural delay slots.
    add_executable(ee_control_flow_ir_fixture ${R5900_TESTS_DIR}/smoke/control_flow_ir_fixture.cpp)
    target_link_libraries(ee_control_flow_ir_fixture PRIVATE ee_core)

    # Scalar 64-bit signed/unsigned comparison lowering regression.
    add_executable(ee_compare_ir_fixture ${R5900_TESTS_DIR}/smoke/compare_ir_fixture.cpp)
    target_link_libraries(ee_compare_ir_fixture PRIVATE ee_core)
    add_executable(ee_scalar_specialize_ir_fixture ${R5900_TESTS_DIR}/smoke/scalar_specialize_ir_fixture.cpp)
    target_link_libraries(ee_scalar_specialize_ir_fixture PRIVATE ee_core)

    add_executable(ee_cop0_write_ir_fixture ${R5900_TESTS_DIR}/smoke/cop0_write_ir_fixture.cpp)
    target_link_libraries(ee_cop0_write_ir_fixture PRIVATE ee_core)

    # R5900 single-precision FCC0 comparison normalization regression.
    add_executable(ee_fpu_compare_ir_fixture ${R5900_TESTS_DIR}/smoke/fpu_compare_ir_fixture.cpp)
    target_link_libraries(ee_fpu_compare_ir_fixture PRIVATE ee_core)

    find_package(Python3 COMPONENTS Interpreter QUIET)
    set(EE_HAVE_LLVM_JIT_TEST FALSE)
    if(Python3_Interpreter_FOUND)
        execute_process(
            COMMAND ${Python3_EXECUTABLE} -c "import llvmlite.binding"
            RESULT_VARIABLE EE_LLVM_BINDING_RESULT
            OUTPUT_QUIET ERROR_QUIET
        )
        if(EE_LLVM_BINDING_RESULT EQUAL 0)
            set(EE_HAVE_LLVM_JIT_TEST TRUE)
        endif()
    endif()


    # Offline synthetic bootstrap test: verifies pin, ZIP layout, cache reuse
    # and path safety; CI never downloads the SDK during this test.
    if(Python3_Interpreter_FOUND)
        add_test(NAME ee_m2_dispatch_trace_analysis
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_analyze_m2_dispatch_trace.py)
        add_test(NAME ee_sdbz_elf_hotspot_xrefs
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_inspect_sdbz_elf_hotspots.py)
        add_test(NAME ee_wgpu_native_sdk_bootstrap
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ensure_wgpu_native.py)
        add_test(NAME vu1_mul_profile_instrumentation
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_build_vu1_aot_profile.py)
    endif()

    # Real wgpu-native compute execution, independent of browser or window.
    if(EE_ENABLE_WEBGPU)
        add_executable(ee_webgpu_native_smoke
            ${R5900_TESTS_DIR}/smoke/ee_webgpu_native_smoke.cpp)
        target_link_libraries(ee_webgpu_native_smoke PRIVATE ee_webgpu_native ee_core)
        add_test(NAME ee_webgpu_native_smoke COMMAND ee_webgpu_native_smoke)
        set_tests_properties(ee_webgpu_native_smoke
            PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME ee_webgpu_native_smoke_texture_upscale COMMAND ee_webgpu_native_smoke)
        set_tests_properties(ee_webgpu_native_smoke_texture_upscale
            PROPERTIES SKIP_RETURN_CODE 77
            ENVIRONMENT "PS2_TEXTURE_UPSCALE=2")
        add_test(NAME ee_webgpu_native_smoke_sprite_edges_1x COMMAND ee_webgpu_native_smoke 1)
        set_tests_properties(ee_webgpu_native_smoke_sprite_edges_1x
            PROPERTIES SKIP_RETURN_CODE 77
            ENVIRONMENT "PS2_SCALE=1;PS2_TEXTURE_UPSCALE=0")
        add_test(NAME ee_webgpu_native_smoke_sprite_edges_2x COMMAND ee_webgpu_native_smoke 2)
        set_tests_properties(ee_webgpu_native_smoke_sprite_edges_2x
            PROPERTIES SKIP_RETURN_CODE 77
            ENVIRONMENT "PS2_SCALE=2;PS2_TEXTURE_UPSCALE=0")
        add_test(NAME ee_webgpu_native_smoke_tile8 COMMAND ee_webgpu_native_smoke)
        set_tests_properties(ee_webgpu_native_smoke_tile8
            PROPERTIES SKIP_RETURN_CODE 77
            ENVIRONMENT "PS2_RASTER_TILE=8;PS2_RASTER_WORKGROUP=8")
        add_test(NAME ee_webgpu_native_smoke_lazy_setup COMMAND ee_webgpu_native_smoke)
        set_tests_properties(ee_webgpu_native_smoke_lazy_setup
            PROPERTIES SKIP_RETURN_CODE 77
            ENVIRONMENT "PS2_RASTER_TILE=8;PS2_RASTER_WORKGROUP=8;PS2_RASTER_LAZY_SETUP=1")
        add_test(NAME ee_webgpu_native_smoke_early_depth COMMAND ee_webgpu_native_smoke)
        set_tests_properties(ee_webgpu_native_smoke_early_depth
            PROPERTIES SKIP_RETURN_CODE 77
            ENVIRONMENT "PS2_RASTER_EARLY_DEPTH=1")
    endif()

    if(Python3_Interpreter_FOUND)
        add_test(NAME ee_issue_microbench_comparison
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ee_issue_counter_comparison.py)
        add_test(NAME ee_issue_microbench_generation
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ee_issue_microbench.py
                    $<TARGET_FILE:ee_issue_trace_candidate>)
        add_test(NAME ee_timing_differential
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ee_timing_differential.py)
        add_test(NAME ee_issue_trace_export
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ee_issue_trace_export.py
                    $<TARGET_FILE:ee_issue_trace_candidate>
                    ${R5900_TESTS_DIR}/fixtures/ee_issue_trace_candidate.csv)
        add_test(NAME iop_module_path_discovery
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_iop_module_paths.py)
        add_test(NAME iop_disc_catalog
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_iop_disc_catalog.py)
        add_test(NAME iop_irx_import_scan
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_iop_irx_imports.py)
        add_test(NAME ps2_system_cnf_boot
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ps2_boot_elf.py)
        add_test(NAME boot_session_orchestration
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_boot_session.py)
        add_test(NAME iop_aot_export_names
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_iop_aot_names.py)
        get_target_property(mips_common_source_dir mips_ir_lifter SOURCE_DIR)
        add_test(NAME iop_function_discovery
            COMMAND ${CMAKE_COMMAND} -E env "MIPS_COMMON_SOURCE_DIR=${mips_common_source_dir}"
                    ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_iop_function_discovery.py)
        add_test(NAME iop_exit_ownership
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_iop_exit_ownership.py)
        add_test(NAME iop_chain_pilot
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_iop_chain_pilot.py)
        # Rebuilding host-only probe headers must relink existing guest
        # objects, never force a fresh ELF-to-LLVM translation.
        add_test(NAME ee_translation_cache_input_split
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_translation_cache_input_split.py)
        add_test(NAME ee_interrupted_append_recovery
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_interrupted_append_recovery.py)
        add_test(NAME ee_known_function_replays
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_known_replays.py)
        add_test(NAME ee_live_cache_miss
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_live_cache_miss.py)
        add_test(NAME ee_launcher_cache_resume
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_launch_ps2_gui.py)
        add_test(NAME ee_known_cache_recovery
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_cache_recovery.py)
        add_test(NAME iop_rom0_runner
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_iop_rom0_runner.py
                    $<TARGET_FILE:iop_rom0_runner>)
        add_test(NAME recomp_discovery_cache
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_recomp_discovery_cache.py
                    $<TARGET_FILE:ee_recomp>)
        if(EXISTS "${R5900_TESTS_DIR}/tools/test_ee_jump_table_cfg.py")
            add_test(NAME ee_jump_table_cfg
                COMMAND ${Python3_EXECUTABLE}
                        ${R5900_TESTS_DIR}/tools/test_ee_jump_table_cfg.py
                        $<TARGET_FILE:ee_recomp>)
        endif()
        add_test(NAME ee_function_overlap
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ee_function_overlap.py
                    $<TARGET_FILE:ee_recomp> $<TARGET_FILE:ee_discovery_audit>)
        add_test(NAME ee_entry_shadow
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ee_entry_shadow.py
                    $<TARGET_FILE:ee_recomp>)
        add_test(NAME ee_worker_isolation
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ee_worker_isolation.py)
        add_test(NAME ee_dedup_experiment
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ee_dedup_experiment.py)
        add_test(NAME ee_dedup_replay
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ee_dedup_replay.py)
        add_test(NAME ee_pointer_table_expansion
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_function_pointer_tables.py)
        add_test(NAME ee_chunked_dispatcher
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_chunked_dispatcher.py)
        if(EE_HAVE_LLVM_JIT_TEST)
            add_test(NAME ee_scalar_memory_pilot
                COMMAND ${Python3_EXECUTABLE}
                        ${R5900_TESTS_DIR}/tools/test_ee_scalar_memory_pilot.py)
            add_test(NAME ee_shared_cop1_add_experiment
                COMMAND ${Python3_EXECUTABLE}
                        ${R5900_TESTS_DIR}/tools/test_ee_shared_cop1_add.py)
            add_test(NAME ee_shared_cop1_mul_experiment
                COMMAND ${Python3_EXECUTABLE}
                        ${R5900_TESTS_DIR}/tools/test_ee_shared_cop1_mul.py)
            add_test(NAME ee_shared_quadword_experiment
                COMMAND ${Python3_EXECUTABLE}
                        ${R5900_TESTS_DIR}/tools/test_ee_shared_quadword.py)
            add_test(NAME ee_shared_observation_experiment
                COMMAND ${Python3_EXECUTABLE}
                        ${R5900_TESTS_DIR}/tools/test_ee_shared_observation.py)
            add_test(NAME ee_helper_inventory_llvm_coff
                COMMAND ${Python3_EXECUTABLE}
                        ${R5900_TESTS_DIR}/tools/test_ee_helper_inventory.py --llvm)
            add_test(NAME ee_native_size_experiment
                COMMAND ${Python3_EXECUTABLE}
                        ${R5900_TESTS_DIR}/tools/test_ee_native_size_experiment.py)
            add_test(NAME ee_native_size_pilot
                COMMAND ${Python3_EXECUTABLE}
                        ${R5900_TESTS_DIR}/tools/test_ee_native_size_pilot.py)
            add_test(NAME ee_vector_discard
                COMMAND ${Python3_EXECUTABLE}
                        ${R5900_TESTS_DIR}/tools/test_ee_vector_discard.py)
            add_test(NAME verify_ir_incremental
                COMMAND ${Python3_EXECUTABLE}
                        ${R5900_TESTS_DIR}/tools/test_verify_ir_incremental.py)
        endif()
        add_test(NAME ee_lowering_cost_audit
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ee_lowering_cost.py)
        add_test(NAME ee_helper_inventory
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ee_helper_inventory.py)
        add_test(NAME ee_instruction_trace_comparator
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_compare_ee_instruction_traces.py
                    ${R5900_TOOLS_DIR}/compare_ee_instruction_traces.py)
        add_test(NAME vu0_trace_comparator
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_compare_vu0_traces.py)
        add_test(NAME vu0_candidate_trace
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_vu0_trace_candidate.py
                    $<TARGET_FILE:ee_vu0_trace_candidate>
                    ${R5900_TOOLS_DIR}/compare_vu0_traces.py)
        add_test(NAME vu0_differential_driver_help
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TOOLS_DIR}/vu0_diff/run_differential.py
                    --help)
        add_test(NAME pcsx2_vu0_installer
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_pcsx2_vu0_installer.py)
        add_test(NAME vu0_differential_x11_config
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_vu0_differential_x11_config.py)
    endif()
    add_test(NAME iop_cpu COMMAND iop_cpu_test)
    add_test(NAME iop_guest_fault_probe COMMAND iop_guest_fault_probe_test)
    add_test(NAME iop_rom0_boot COMMAND iop_rom0_boot_test)
    add_test(NAME iop_hw COMMAND iop_hw_test)
    add_test(NAME iop_timer5_exception COMMAND iop_timer5_exception_test)
    add_test(NAME iop_dma_icr COMMAND iop_dma_icr_test)
    add_test(NAME iop_dma_global_enable COMMAND iop_dma_global_enable_test)
    add_test(NAME iop_dma_sif_channels COMMAND iop_dma_sif_channels_test)
    add_test(NAME sif1_dma_registers COMMAND sif1_dma_registers_test)
    add_test(NAME sif1_ee_to_iop COMMAND sif1_ee_to_iop_test)
    add_test(NAME sif1_ee_chain COMMAND sif1_ee_chain_test)
    add_test(NAME sif0_iop_to_ee COMMAND sif0_iop_to_ee_test)
    add_test(NAME sif_dma_roundtrip COMMAND sif_dma_roundtrip_test)
    add_test(NAME sif0_dma_invalid_tags COMMAND sif0_dma_invalid_tags_test)
    add_test(NAME sif1_dma_invalid_tags COMMAND sif1_dma_invalid_tags_test)
    add_test(NAME iop_sif_handoff COMMAND iop_sif_handoff_test)
    add_test(NAME iop_sif_mmio_link COMMAND iop_sif_mmio_link_test)
    add_test(NAME iop_irx_loader COMMAND iop_irx_loader_test)
    add_test(NAME iop_irx_export_link COMMAND iop_irx_export_link_test)
    add_test(NAME iop_sysclib_memory COMMAND iop_sysclib_memory_test)
    add_test(NAME iop_sysclib_string COMMAND iop_sysclib_string_test)
    add_test(NAME iop_sysclib_ctype COMMAND iop_sysclib_ctype_test)
    add_test(NAME iop_kernel COMMAND iop_kernel_test)
    add_test(NAME iop_kernel_hle_bridge COMMAND iop_kernel_hle_bridge_test)
    add_test(NAME iop_scheduler_cache COMMAND iop_scheduler_cache_test)
    add_test(NAME iop_sifman_bridge COMMAND iop_sifman_bridge_test)
    add_test(NAME iop_sif_dma COMMAND iop_sif_dma_test)
    add_test(NAME iop_sif1_bridge COMMAND iop_sif1_bridge_test)
    add_test(NAME iop_sifcmd_bridge COMMAND iop_sifcmd_bridge_test)
    add_test(NAME iop_disc_loader COMMAND iop_disc_loader_test)
    add_test(NAME iop_cdvd COMMAND iop_cdvd_test)
    add_test(NAME iop_folder_sector_source COMMAND iop_folder_sector_source_test)
    add_test(NAME iop_cdvdman_bridge COMMAND iop_cdvdman_bridge_test)
    add_test(NAME iop_sif_rpc_bridge COMMAND iop_sif_rpc_bridge_test)
    add_test(NAME decoder COMMAND ee_decoder_test)
    add_test(NAME dispatcher COMMAND ee_dispatcher_test)
    add_test(NAME ee_dispatch_interrupt COMMAND ee_dispatch_interrupt_test)
    add_test(NAME ee_cop0_write COMMAND ee_cop0_write_test)
    add_test(NAME ee_memory_alias COMMAND ee_memory_alias_test)
    add_test(NAME ee_physical_bus COMMAND ee_physical_bus_test)
    add_test(NAME ee_intc COMMAND ee_intc_test)
    add_test(NAME ee_dmac COMMAND ee_dmac_test)
    add_test(NAME ee_ipu COMMAND ee_ipu_test)
    add_test(NAME ee_spr_dma COMMAND ee_spr_dma_test)
    add_test(NAME ee_fromspr_chain COMMAND ee_fromspr_chain_test)
    add_test(NAME ee_spr_interleave COMMAND ee_spr_interleave_test)
    add_test(NAME ee_tospr_chain COMMAND ee_tospr_chain_test)
    add_test(NAME ee_device_dma COMMAND ee_device_dma_test)
    add_test(NAME ee_gif_path3 COMMAND ee_gif_path3_test)
    add_test(NAME ee_gs_state COMMAND ee_gs_state_test)
    add_test(NAME ee_webgpu_bridge COMMAND ee_webgpu_bridge_test)
    add_test(NAME ee_gs_display COMMAND ee_gs_display_test)
    add_test(NAME ee_gs_vram COMMAND ee_gs_vram_test)
    add_test(NAME ee_gs_psmct24 COMMAND ee_gs_psmct24_test)
    add_test(NAME ee_gs_psmct16 COMMAND ee_gs_psmct16_test)
    add_test(NAME ee_gs_psmct16s COMMAND ee_gs_psmct16s_test)
    add_test(NAME ee_gs_psmt8 COMMAND ee_gs_psmt8_test)
    add_test(NAME ee_gs_psmt4 COMMAND ee_gs_psmt4_test)
    add_test(NAME ee_gs_clut COMMAND ee_gs_clut_test)
    add_test(NAME ee_gs_psmt_high COMMAND ee_gs_psmt_high_test)
    add_test(NAME ee_gs_depth COMMAND ee_gs_depth_test)
    add_test(NAME ee_gs_local_copy COMMAND ee_gs_local_copy_test)
    add_test(NAME ee_gs_download COMMAND ee_gs_download_test)
    add_test(NAME ee_gs_download_dma COMMAND ee_gs_download_dma_test)
    add_test(NAME ee_gs_hwreg COMMAND ee_gs_hwreg_test)
    add_test(NAME ee_gs_hwreg_gif_dma COMMAND ee_gs_hwreg_gif_dma_test)
    add_test(NAME ee_ram_interpreter COMMAND ee_ram_interpreter_test)
    add_test(NAME ee_scalar_constant COMMAND ee_scalar_constant_test)
    add_test(NAME ee_ram_tlb COMMAND ee_ram_tlb_test)
    add_test(NAME ee_scratchpad COMMAND ee_scratchpad_test)
    add_test(NAME ee_vu0_memory_map COMMAND ee_vu0_memory_map_test)
    add_test(NAME ee_unaligned_memory COMMAND ee_unaligned_memory_test)
    add_test(NAME vu0_runtime COMMAND ee_vu0_runtime_test)
    add_test(NAME vu0_macro_fmac COMMAND ee_vu0_macro_fmac_test)
    add_test(NAME ee_vu0_indexed_macro COMMAND ee_vu0_indexed_macro_test)
    add_test(NAME ee_vsync_flag COMMAND ee_vsync_flag_test)
    add_test(NAME ee_scanout_clock COMMAND ee_scanout_clock_test)
    if(TARGET ee_patch_vsync_test)
        add_test(NAME ee_patch_vsync COMMAND ee_patch_vsync_test)
    endif()
    add_test(NAME ee_host_timer_deadline COMMAND ee_host_timer_deadline_test)
    add_test(NAME ee_issue_timing_probe COMMAND ee_issue_timing_probe_test)
    add_test(NAME ee_runtime_profile COMMAND ee_runtime_profile_test)
    add_test(NAME ee_iop_service_attribution COMMAND ee_iop_service_attribution_test)
    add_test(NAME ee_cycle_scheduler COMMAND ee_cycle_scheduler_test)
    add_test(NAME ee_issue_trace_replay COMMAND ee_issue_trace_replay_test)
    add_test(NAME ee_issue_trace_candidate COMMAND ee_issue_trace_candidate ${R5900_TESTS_DIR}/fixtures/ee_issue_trace_candidate.csv 1 3)
    set_tests_properties(ee_issue_trace_candidate PROPERTIES PASS_REGULAR_EXPRESSION "candidate_issue_cycles=8")
    add_test(NAME multi_function COMMAND ee_multi_test)
    add_test(NAME function_discovery COMMAND ee_function_discovery_test)
    add_test(NAME elf_symbol_stride COMMAND ee_elf_symbol_stride_test)
    add_test(NAME smoke COMMAND ee_smoke_test)
    add_test(NAME mmi_ops COMMAND ee_mmi_ops_test)
    if(Python3_EXECUTABLE)
        add_test(NAME ee_vu1_aot_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_vu1_aot_runtime.py
                    $<TARGET_FILE:ee_vu1_aot_fixture>
                    $<TARGET_FILE:vu1_recomp>
                    ${R5900_TOOLS_DIR}/build_vu1_aot.py)
        set_tests_properties(ee_vu1_aot_runtime PROPERTIES SKIP_RETURN_CODE 77)
    endif()
    if(EE_HAVE_LLVM_JIT_TEST)
        add_test(NAME ee_vu1_integer_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_vu1_integer_ir_runtime.py
                    $<TARGET_FILE:ee_vu1_ir_fixture>)
        add_test(NAME fpu_compare_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_fpu_compare_ir_runtime.py
                    $<TARGET_FILE:ee_fpu_compare_ir_fixture>)
        add_test(NAME vu0_transfer_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_vu0_transfer_ir_runtime.py
                    $<TARGET_FILE:ee_vu0_transfer_ir_fixture>
                    $<TARGET_FILE:ee_vu0_jit_helpers>)
        add_test(NAME vu0_quadword_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_vu0_quadword_ir_runtime.py
                    $<TARGET_FILE:ee_vu0_transfer_ir_fixture>
                    $<TARGET_FILE:ee_cop0_jit_helpers>)
        add_test(NAME ee_alignment_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_ee_alignment_ir_runtime.py
                    $<TARGET_FILE:ee_vu0_transfer_ir_fixture>
                    $<TARGET_FILE:ee_cop0_jit_helpers>)
        add_test(NAME ee_strict_word_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_ee_strict_word_ir_runtime.py
                    $<TARGET_FILE:ee_strict_word_ir_fixture>
                    $<TARGET_FILE:ee_strict_word_jit_helpers>)
        add_test(NAME ee_checked_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_ee_checked_ir_runtime.py
                    $<TARGET_FILE:ee_checked_ir_fixture>
                    $<TARGET_FILE:ee_cop0_jit_helpers>)
        add_test(NAME compare_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_compare_ir_runtime.py
                    $<TARGET_FILE:ee_compare_ir_fixture>)
        add_test(NAME scalar_specialize_ir_runtime
                    COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_scalar_specialize_ir_runtime.py
                    $<TARGET_FILE:ee_scalar_specialize_ir_fixture>)
        add_test(NAME ee_p5o_cop1_residency
            COMMAND ${CMAKE_COMMAND} -E env PS2_TEST_EE_EXECUTION_PILOTS=1
                    ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_fpu_compare_ir_runtime.py
                    $<TARGET_FILE:ee_fpu_compare_ir_fixture>)
        add_test(NAME ee_p5o_vu0_operands
            COMMAND ${CMAKE_COMMAND} -E env PS2_TEST_EE_EXECUTION_PILOTS=2
                    ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_vu0_transfer_ir_runtime.py
                    $<TARGET_FILE:ee_vu0_transfer_ir_fixture>
                    $<TARGET_FILE:ee_vu0_jit_helpers>)
        add_test(NAME ee_p5o_accounting
            COMMAND ${CMAKE_COMMAND} -E env PS2_TEST_EE_EXECUTION_PILOTS=4
                    ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_scalar_specialize_ir_runtime.py
                    $<TARGET_FILE:ee_scalar_specialize_ir_fixture>)
        add_test(NAME ee_p5o_accounting_observer
            COMMAND ${CMAKE_COMMAND} -E env PS2_TEST_EE_EXECUTION_PILOTS=4
                    ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_ee_timing_observer_ir_runtime.py
                    $<TARGET_FILE:ee_control_flow_ir_fixture>)
        foreach(mask 1 2 3 4 8 16 32 64 124 128 256)
            add_test(NAME ee_p5o_vu1_registers_${mask}
                COMMAND ${CMAKE_COMMAND} -E env PS2_TEST_VU1_REGISTER_PILOTS=${mask}
                        ${Python3_EXECUTABLE}
                        ${R5900_TESTS_DIR}/smoke/test_vu1_integer_ir_runtime.py
                        $<TARGET_FILE:ee_vu1_ir_fixture>)
        endforeach()
        add_test(NAME ee_source_lowering_comparison
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_compare_ee_source_lowering.py)
        add_test(NAME ee_packed_native_audit
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_audit_ee_packed_native.py)
        add_test(NAME cop0_write_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_cop0_write_ir_runtime.py
                    $<TARGET_FILE:ee_cop0_write_ir_fixture>
                    $<TARGET_FILE:ee_cop0_jit_helpers>)
        add_test(NAME object_emission_and_dispatch
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_object_emission.py
                    $<TARGET_FILE:ee_compare_ir_fixture>
                    ${R5900_TOOLS_DIR}/verify_ir.py
                    ${R5900_TOOLS_DIR}/link_native_objects.py
                    ${PROJECT_SOURCE_DIR})
        add_test(NAME ee_timing_observer_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_ee_timing_observer_ir_runtime.py
                    $<TARGET_FILE:ee_control_flow_ir_fixture>)
        # Independent synthetic ELF scenarios run in four parallel CI jobs;
        # omitting the optional argument still executes the complete suite.
        foreach(game_shard RANGE 0 3)
            add_test(NAME game_runner_end_to_end_${game_shard}
                COMMAND ${Python3_EXECUTABLE}
                        ${R5900_TESTS_DIR}/tools/test_game_runner.py
                        ${PROJECT_SOURCE_DIR}
                        ${PROJECT_BINARY_DIR}
                        $<TARGET_FILE:ee_game_runner>
                        ${game_shard})
        endforeach()
        if(EXISTS "${R5900_TESTS_DIR}/tools/test_ee_patch_vsync.py")
            add_test(NAME ee_patch_vsync_native
                COMMAND ${Python3_EXECUTABLE}
                        ${R5900_TESTS_DIR}/tools/test_ee_patch_vsync.py
                        --recomp $<TARGET_FILE:ee_recomp>
                        --runner $<TARGET_FILE:ee_game_runner>
                        --source-root ${PROJECT_SOURCE_DIR}
                        --tools ${R5900_TOOLS_DIR})
            set_tests_properties(ee_patch_vsync_native PROPERTIES TIMEOUT 180)
        endif()
        add_test(NAME ps2autotests_harness
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ps2autotests_harness.py)
        add_test(NAME ee_native_thread_scheduler
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ee_thread_scheduler.py
                    --build-dir ${PROJECT_BINARY_DIR}
                    --work-dir ${PROJECT_BINARY_DIR}/ee-thread-scheduler-test)
        set_tests_properties(ee_native_thread_scheduler PROPERTIES TIMEOUT 180)
        add_test(NAME ee_r5900_mult_gpr
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ee_mult_gpr.py
                    --build-dir ${PROJECT_BINARY_DIR}
                    --work-dir ${PROJECT_BINARY_DIR}/ee-mult-gpr-test)
        set_tests_properties(ee_r5900_mult_gpr PROPERTIES TIMEOUT 180)
        add_test(NAME ee_sif0_stop_dma
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ee_sif0_stop_dma.py
                    --build-dir ${PROJECT_BINARY_DIR}
                    --work-dir ${PROJECT_BINARY_DIR}/ee-sif0-stop-test)
        set_tests_properties(ee_sif0_stop_dma PROPERTIES TIMEOUT 180)
        add_test(NAME ee_memory_size_hle
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/tools/test_ee_memory_size.py
                    --build-dir ${PROJECT_BINARY_DIR}
                    --work-dir ${PROJECT_BINARY_DIR}/ee-memory-size-test)
        set_tests_properties(ee_memory_size_hle PROPERTIES TIMEOUT 180)

        # Native Python integration tests select their own compatible linker:
        # Windows LLVM clang++ accepts the generated GNU-style driver flags,
        # while the configured CMake compiler may be MSVC cl.exe. Never force
        # CMAKE_CXX_COMPILER into the test environment, since it can override
        # an explicit caller CXX and make link_native_objects.py invoke cl.exe.
        # See select_native_link_compiler() in tools/link_native_objects.py.

        add_test(NAME control_flow_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_control_flow_ir_runtime.py
                    $<TARGET_FILE:ee_control_flow_ir_fixture>)
        add_test(NAME guest_instruction_attempts_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_guest_instruction_attempts_ir_runtime.py
                    $<TARGET_FILE:ee_control_flow_ir_fixture>)
        add_test(NAME guest_loop_yield_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_guest_loop_yield_ir_runtime.py
                    $<TARGET_FILE:ee_control_flow_ir_fixture>)
        add_test(NAME ee_trace_helper_optimizer
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_trace_helper_optimizer.py
                    $<TARGET_FILE:ee_mmi_ir_fixture>)
        add_test(NAME mmi_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_mmi_ir_runtime.py
                    $<TARGET_FILE:ee_mmi_ir_fixture>)
        add_test(NAME mmi0_extended_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_mmi0_extended_ir_runtime.py
                    $<TARGET_FILE:ee_mmi0_extended_ir_fixture>)
        add_test(NAME mmi_hilo_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_mmi_hilo_ir_runtime.py
                    $<TARGET_FILE:ee_mmi_hilo_ir_fixture>)
        add_test(NAME mmi_var_shift_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_mmi_var_shift_ir_runtime.py
                    $<TARGET_FILE:ee_mmi_word_ir_fixture>)
        add_test(NAME mmi_psravw_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_mmi_var_shift_ir_runtime.py
                    $<TARGET_FILE:ee_mmi_word_ir_fixture> psravw)
        add_test(NAME mmi_interleave_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_mmi_interleave_ir_runtime.py
                    $<TARGET_FILE:ee_mmi_word_ir_fixture>)
        add_test(NAME mmi2_permute_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_mmi_permute_ir_runtime.py
                    $<TARGET_FILE:ee_mmi_word_ir_fixture> mmi2)
        add_test(NAME mmi3_permute_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_mmi_permute_ir_runtime.py
                    $<TARGET_FILE:ee_mmi_word_ir_fixture> mmi3)
        add_test(NAME mmi_divbw_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_mmi_divbw_ir_runtime.py
                    $<TARGET_FILE:ee_mmi_word_ir_fixture>)
        add_test(NAME mmi_halfword_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_mmi_halfword_ir_runtime.py
                    $<TARGET_FILE:ee_mmi_word_ir_fixture>)
        add_test(NAME mmi_mac_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_mmi_mac_ir_runtime.py
                    $<TARGET_FILE:ee_mmi_word_ir_fixture>)
        add_test(NAME mmi_word_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_mmi_word_ir_runtime.py
                    $<TARGET_FILE:ee_mmi_word_ir_fixture>)
    else()
        message(STATUS "llvmlite not found: omitting mmi_ir_runtime CTest")
    endif()
    if(EE_HAVE_LLVM_JIT_TEST)
        add_test(NAME div1_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_div1_ir_runtime.py
                    $<TARGET_FILE:ee_div1_ir_fixture>)
        add_test(NAME mmi1_ir_runtime
            COMMAND ${Python3_EXECUTABLE}
                    ${R5900_TESTS_DIR}/smoke/test_mmi1_ir_runtime.py
                    $<TARGET_FILE:ee_mmi1_ir_fixture>)
    endif()
    set_tests_properties(multi_function smoke PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
endif()

# Apply profiling symbols only to project targets. Existing build types and
# optimisation flags are retained; do not turn on symbols for dependencies.
if(EE_ENABLE_PROFILING_SYMBOLS)
    if(NOT WIN32 OR NOT (MSVC OR CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC"))
        message(FATAL_ERROR "EE_ENABLE_PROFILING_SYMBOLS requires a Windows MSVC-compatible toolchain")
    endif()
    get_property(EE_SYMBOL_TARGETS DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(target IN LISTS EE_SYMBOL_TARGETS)
        get_target_property(target_type ${target} TYPE)
        if(NOT target_type MATCHES "^(EXECUTABLE|STATIC_LIBRARY|SHARED_LIBRARY|MODULE_LIBRARY|OBJECT_LIBRARY)$")
            continue()
        endif()
        if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
            target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX>:/Z7>")
        else()
            target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX>:-g;-gcodeview>")
        endif()
        if(target_type MATCHES "^(EXECUTABLE|SHARED_LIBRARY|MODULE_LIBRARY)$")
            target_link_options(${target} PRIVATE "LINKER:/DEBUG:FULL"
                "LINKER:/OPT:REF" "LINKER:/OPT:ICF")
        endif()
    endforeach()
endif()

# Apply warning policy only to project targets, not FetchContent raylib/GLFW.
get_property(EE_PROJECT_TARGETS DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(target IN LISTS EE_PROJECT_TARGETS)
    if(target STREQUAL "mips_raudio")
        continue()
    endif()
    get_target_property(target_type ${target} TYPE)
    if(NOT target_type MATCHES "^(EXECUTABLE|STATIC_LIBRARY|SHARED_LIBRARY|MODULE_LIBRARY|OBJECT_LIBRARY)$")
        continue()
    endif()
    # Standard C/C++ CRT APIs are intentionally portable. The Windows UCRT
    # annotates them as deprecated in favor of Microsoft-specific variants.
    # This opts into standard CRT usage, not general deprecation suppression.
    if(WIN32 AND (MSVC OR CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC"))
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX>:/W3>")
        set_property(TARGET ${target} PROPERTY COMPILE_WARNING_AS_ERROR "${EE_MSVC_WARNINGS_AS_ERRORS}")
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "^(Clang|AppleClang)$")
        set_property(TARGET ${target} PROPERTY COMPILE_WARNING_AS_ERROR "${EE_CLANG_WARNINGS_AS_ERRORS}")
    else()
        set_property(TARGET ${target} PROPERTY COMPILE_WARNING_AS_ERROR ON)
    endif()
endforeach()
