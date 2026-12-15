# SPDX-License-Identifier: GPL-2.0-or-later

foreach(suffix "" "_nt6")
    add_asm_files(ntdllsys${suffix}_asm ${CMAKE_CURRENT_LIST_DIR}/ntdll${suffix}.S)
    add_library(ntdllsys${suffix} STATIC ${ntdllsys${suffix}_asm})
    target_include_directories(ntdllsys${suffix} PRIVATE ${CMAKE_CURRENT_LIST_DIR}/include)
    set_target_properties(ntdllsys${suffix} PROPERTIES LINKER_LANGUAGE "C")
    if(NOT ARCH STREQUAL "ia64")
        add_dependencies(ntdllsys${suffix} asm)
    endif()
endforeach()
