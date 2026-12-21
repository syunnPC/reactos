
include_directories(
    ${REACTOS_SOURCE_DIR}/sdk/lib/crt/include
    ${REACTOS_SOURCE_DIR}/sdk/include/c++)

# We need different things, depending on the compiler
if(MSVC)
    list(APPEND SOURCE
        ehvec.cpp
        new_nothrow.cpp
        terminate.cpp
        typeinfo.cpp)
    if(ARCH STREQUAL "i386")
        add_asm_files(cpprt_asm i386/cpprt.s)
    elseif(ARCH STREQUAL "amd64")
        add_asm_files(cpprt_asm amd64/cpprt.s)
    elseif(ARCH STREQUAL "arm")
        add_asm_files(cpprt_asm arm/cpprt.s)
    endif()
else()
    list(APPEND SOURCE
        __cxa_pure_virtual.cpp)
endif()

if(USE_FREESTANDING_CPPRT)
    list(APPEND SOURCE new.cpp guard.cpp rtti.cpp)
    if(ARCH STREQUAL "ia64")
        list(APPEND SOURCE atexit.cpp ia64/wndproc.S)
    endif()
endif()

add_library(cpprt ${SOURCE} ${cpprt_asm})
add_dependencies(cpprt xdk)

if(NOT USE_FREESTANDING_CPPRT)
    set_target_cpp_properties(cpprt WITH_EXCEPTIONS)
    if(NOT MSVC)
        target_link_libraries(cpprt libsupc++)
    endif()
endif()

if(USE_FREESTANDING_CPPRT)
    add_executable(cpprt_test EXCLUDE_FROM_ALL test.cpp)
    set_target_cpp_properties(cpprt_test WITH_RTTI)
    set_module_type(cpprt_test win32cui)
    target_link_libraries(cpprt_test cpprt uuid)
    add_importlibs(cpprt_test msvcrt kernel32 ntdll)
    add_dependencies(cpprt_test psdk)
endif()
