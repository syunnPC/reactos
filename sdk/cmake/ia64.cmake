# SPDX-License-Identifier: GPL-2.0-or-later

set_property(GLOBAL PROPERTY TARGET_SUPPORTS_SHARED_LIBS TRUE)
set(CMAKE_EXECUTABLE_SUFFIX ".exe")
set(CMAKE_SHARED_LIBRARY_SUFFIX ".dll")
set(CMAKE_SHARED_MODULE_SUFFIX ".dll")
set(CMAKE_LINK_DEF_FILE_FLAG "--def=")
foreach(lang C CXX ASM)
    set(CMAKE_SHARED_LIBRARY_CREATE_${lang}_FLAGS "")
    set(CMAKE_SHARED_MODULE_CREATE_${lang}_FLAGS "")
    set(CMAKE_${lang}_CREATE_SHARED_LIBRARY "${CMAKE_${lang}_LINK_EXECUTABLE} --dll")
    set(CMAKE_${lang}_CREATE_SHARED_MODULE "${CMAKE_${lang}_CREATE_SHARED_LIBRARY}")
endforeach()
set(CMAKE_RC_OUTPUT_EXTENSION ".res")
set(RC_OUTPUT_FORMAT res)

function(set_entrypoint MODULE ENTRYPOINT)
    target_link_options(${MODULE} PRIVATE "--entry=${ENTRYPOINT}")
endfunction()

function(set_subsystem MODULE SUBSYSTEM)
    if(SUBSYSTEM STREQUAL "7")
        set(SUBSYSTEM posix)
    elseif(SUBSYSTEM STREQUAL "10")
        set(SUBSYSTEM efi-app)
    elseif(SUBSYSTEM STREQUAL "11")
        set(SUBSYSTEM efi-boot)
    endif()
    target_link_options(${MODULE} PRIVATE "--subsystem=${SUBSYSTEM}")
endfunction()

function(set_image_base MODULE IMAGE_BASE)
    target_link_options(${MODULE} PRIVATE "--image-base=${IMAGE_BASE}")
endfunction()

function(set_module_type_toolchain MODULE TYPE)
    set_property(TARGET ${MODULE} APPEND PROPERTY LINK_DEPENDS
        "${IA64_PE_DIR}/ia64pe.py" "${IA64_PE_DIR}/image.lds" "${IA64_PE_DIR}/delayload.S")
endfunction()
