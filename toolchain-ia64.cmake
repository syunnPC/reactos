# SPDX-License-Identifier: GPL-2.0-or-later

set(ARCH ia64 CACHE STRING "Target architecture")
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR ia64)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_USER_MAKE_RULES_OVERRIDE "${CMAKE_CURRENT_LIST_DIR}/overrides-gcc.cmake")
set(CMAKE_TRY_COMPILE_PLATFORM_VARIABLES IA64_BINUTILS_PREFIX)

set(IA64_BINUTILS_PREFIX ia64-linux-gnu- CACHE STRING "GNU IA-64 binutils prefix")
find_program(CMAKE_C_COMPILER ia64-reactos-elf-gcc REQUIRED)
find_program(CMAKE_CXX_COMPILER ia64-reactos-elf-g++ REQUIRED)
set(CMAKE_ASM_COMPILER "${CMAKE_C_COMPILER}")
foreach(tool AR RANLIB NM OBJCOPY OBJDUMP)
    string(TOLOWER "${tool}" name)
    find_program(CMAKE_${tool} "${IA64_BINUTILS_PREFIX}${name}" REQUIRED)
endforeach()

# Reserve the high FP bank for firmware and avoid live rotating predicates across NT calls.
set(ia64_flags "-ffreestanding -fpic -fms-extensions -funwind-tables -mfixed-range=f32-f127,p16-p63")
string(APPEND ia64_flags " -D__cdecl= -D__stdcall= -D__fastcall= -D__thiscall=")
set(CMAKE_C_FLAGS_INIT "${ia64_flags}")
set(CMAKE_CXX_FLAGS_INIT "${ia64_flags} -fno-exceptions -fno-rtti")

set(IA64_PE_DIR "${CMAKE_CURRENT_LIST_DIR}/sdk/tools/ia64pe")
find_program(IA64_PYTHON NAMES python3 REQUIRED)
execute_process(COMMAND "${CMAKE_C_COMPILER}" -print-libgcc-file-name
                OUTPUT_VARIABLE ia64_libgcc OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT EXISTS "${ia64_libgcc}")
    message(FATAL_ERROR "The IA-64 compiler runtime was not found")
endif()

foreach(lang C CXX ASM)
    set(CMAKE_${lang}_LINK_EXECUTABLE
        "\"${IA64_PYTHON}\" \"${IA64_PE_DIR}/ia64pe.py\" --cross \"${IA64_BINUTILS_PREFIX}\" <LINK_FLAGS> -o <TARGET> <OBJECTS> <LINK_LIBRARIES> \"${ia64_libgcc}\"")
endforeach()
