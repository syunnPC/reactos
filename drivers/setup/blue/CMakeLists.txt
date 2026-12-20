
include_directories(${REACTOS_SOURCE_DIR}/sdk/include/reactos/drivers
                    ${CMAKE_CURRENT_BINARY_DIR})

set(oem_font ${REACTOS_SOURCE_DIR}/media/vgafonts/437-8x8.bin)
add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/glyphs.h
    COMMAND ${CMAKE_COMMAND} -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/glyphs.h
            -DOEM_FONT=${oem_font} -P ${CMAKE_CURRENT_SOURCE_DIR}/font.cmake
    DEPENDS font.cmake unifont_jp.hex ${oem_font}
    VERBATIM)

add_library(blue_screen STATIC render.c text.c ${CMAKE_CURRENT_BINARY_DIR}/glyphs.h)
add_dependencies(blue_screen psdk bugcodes)

list(APPEND SOURCE
    blue.c
    framebuffer.c
    blue.h
    screen.h)

if(ARCH STREQUAL "i386" OR ARCH STREQUAL "amd64")
    list(APPEND SOURCE font.c vga.c)
endif()

add_library(blue MODULE ${SOURCE} blue.rc)
set_module_type(blue kernelmodedriver)
target_link_libraries(blue blue_screen)
add_importlibs(blue ntoskrnl hal)
add_pch(blue blue.h SOURCE)
add_cd_file(TARGET blue DESTINATION reactos/system32/drivers NO_CAB FOR all)
