
add_definitions(
    -DWIN32
    -DNDEBUG=
    -D_WINDOWS
    -DPNG_BUILD_DLL)

spec2def(libpng.dll libpng.spec ADD_IMPORTLIB)

list(APPEND SOURCE
    png.c
    pngerror.c
    pngget.c
    pngmem.c
    pngpread.c
    pngread.c
    pngrio.c
    pngrtran.c
    pngrutil.c
    pngset.c
    pngtrans.c
    pngwio.c
    pngwrite.c
    pngwtran.c
    pngwutil.c)

add_library(libpng MODULE ${SOURCE} ${CMAKE_CURRENT_BINARY_DIR}/libpng.def)
target_include_directories(libpng PUBLIC ${REACTOS_SOURCE_DIR}/sdk/include/reactos/libs/libpng)

# This source distribution omits libpng's arm/ filter implementations.
if(ARCH STREQUAL "arm64" OR ARCH STREQUAL "arm")
    target_compile_definitions(libpng PRIVATE PNG_ARM_NEON_OPT=0)
elseif(ARCH STREQUAL "ia64")
    # ia64pe exports symbols from libpng.spec after the ELF link.
    target_compile_definitions(libpng PRIVATE PNG_IMPEXP=)
endif()

set_module_type(libpng win32dll)
target_link_libraries(libpng zlib ${PSEH_LIB})
add_importlibs(libpng msvcrt kernel32 ntdll)
add_cd_file(TARGET libpng DESTINATION reactos/system32 FOR all)
