# SPDX-License-Identifier: GPL-2.0-or-later

cmake_minimum_required(VERSION 3.20)
project(ia64pe_tests C ASM)
enable_testing()

get_filename_component(sdk "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
include("${sdk}/cmake/ia64.cmake")
find_program(HOST_CC NAMES cc gcc clang REQUIRED NO_CMAKE_FIND_ROOT_PATH)
file(GLOB xdk_headers CONFIGURE_DEPENDS "${sdk}/include/xdk/*.h")
add_custom_command(OUTPUT hpp
    COMMAND "${HOST_CC}" "${sdk}/tools/hpp/hpp.c" -o hpp
    DEPENDS "${sdk}/tools/hpp/hpp.c")
add_custom_command(OUTPUT ntdef.h
    COMMAND "${CMAKE_CURRENT_BINARY_DIR}/hpp" ntdef.template.h "${CMAKE_CURRENT_BINARY_DIR}/ntdef.h"
    WORKING_DIRECTORY "${sdk}/include/xdk"
    DEPENDS hpp ${xdk_headers})

include_directories(
    "${CMAKE_CURRENT_BINARY_DIR}"
    "${sdk}/include/psdk"
    "${sdk}/include/ddk"
    "${sdk}/include/reactos/edk2"
    "${sdk}/include/vcruntime"
    "${sdk}/include/crt"
    "${sdk}/include/reactos"
    "${sdk}/include"
    "${sdk}/lib/pseh/include")

add_compile_options(-Wall -Wextra -Werror)
add_library(globals STATIC data.c "${sdk}/lib/wdmguid/wdmguid.c")
target_include_directories(globals PRIVATE "${sdk}/include/reactos/libs")
add_executable(sample module.c sum.c ntdef.h)
target_compile_definitions(sample PRIVATE TEST_DLL)
target_link_options(sample PRIVATE --entry=DllMain --dll --export=Sum --export-data=Value)
set_target_properties(sample PROPERTIES SUFFIX ".dll")

add_executable(native module.c ntdef.h)
target_link_options(native PRIVATE --entry=NativeEntry "--implib=${CMAKE_CURRENT_SOURCE_DIR}/sample.def")
set_property(TARGET native APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/sample.def")
set_target_properties(native PROPERTIES SUFFIX ".exe")

add_library(segments MODULE segments.c segments.def ntdef.h)
target_link_options(segments PRIVATE --merge-rdata)
set_target_properties(segments PROPERTIES PREFIX "")
set_entrypoint(segments 0)
set_subsystem(segments console)
set_module_type_toolchain(segments win32dll)

add_executable(bootia64 entry.c delay.c load.c sum.c images.S ntdef.h)
target_link_options(bootia64 PRIVATE --entry=Entry --subsystem=efi-app
    "--implib=${CMAKE_CURRENT_SOURCE_DIR}/delay.def" --delayload=delayed.dll)
set_property(TARGET bootia64 APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/delay.def")
set_target_properties(bootia64 PROPERTIES SUFFIX ".efi")
set_source_files_properties(images.S PROPERTIES OBJECT_DEPENDS
    "${CMAKE_CURRENT_BINARY_DIR}/sample.dll;${CMAKE_CURRENT_BINARY_DIR}/native.exe")

foreach(target sample native bootia64)
    target_link_libraries(${target} PRIVATE globals)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS
                 "${IA64_PE_DIR}/ia64pe.py" "${IA64_PE_DIR}/image.lds" "${IA64_PE_DIR}/delayload.S")
endforeach()

add_test(NAME ia64pe COMMAND "${IA64_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/check.py"
         $<TARGET_FILE:bootia64> $<TARGET_FILE:sample> $<TARGET_FILE:native>)
add_test(NAME ia64pe_sections COMMAND "${IA64_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/check.py"
         --sections $<TARGET_FILE:segments>)

if(IA64_QEMU AND IA64_FIRMWARE)
    add_test(NAME ia64pe_execution
        COMMAND "${IA64_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/boot.py"
                "${IA64_QEMU}" "${IA64_FIRMWARE}" $<TARGET_FILE:bootia64>)
    set_tests_properties(ia64pe_execution PROPERTIES TIMEOUT 45)
endif()
