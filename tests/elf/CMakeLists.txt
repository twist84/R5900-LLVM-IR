cmake_minimum_required(VERSION 3.20)
project(ee_elf_symbol_stride LANGUAGES CXX)

enable_testing()
add_executable(ee_elf_symbol_stride_test
    elf_symbol_stride_test.cpp
    ../../src/elf/elf_loader.cpp)
target_include_directories(ee_elf_symbol_stride_test PRIVATE ../../include/ee)
target_compile_features(ee_elf_symbol_stride_test PRIVATE cxx_std_23)
set_target_properties(ee_elf_symbol_stride_test PROPERTIES CXX_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(ee_elf_symbol_stride_test PRIVATE /W3 /WX /permissive-)
    target_compile_definitions(ee_elf_symbol_stride_test PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(ee_elf_symbol_stride_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME elf_symbol_stride COMMAND ee_elf_symbol_stride_test)
