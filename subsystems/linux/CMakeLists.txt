spec2def(lxabi.dll lxabi.spec)
if(ARCH STREQUAL "arm64")
    add_asm_files(lxabi_asm arm64/signal.S)
elseif(ARCH STREQUAL "ia64")
    add_asm_files(lxabi_asm ia64/entry.S)
else()
    add_asm_files(lxabi_asm entry.S signal.S)
endif()
add_library(lxabi MODULE
    abi.c
    drm.c
    surface.c
    drmfs.c
    file.c
    ipc.c
    tmpfs.c
    inotify.c
    input.c
    inputfs.c
    pty.c
    vt.c
    vfs.c
    signals.c
    frame.c
    socket.c
    inet.c
    poll.c
    futex.c
    memory.c
    process.c
    time.c
    ${lxabi_asm}
    ${CMAKE_CURRENT_BINARY_DIR}/lxabi.def)
set_module_type(lxabi nativedll ENTRYPOINT 0)
target_link_libraries(lxabi ntsurface smlib ntcon rtl_vista libcntpr ${PSEH_LIB})
add_importlibs(lxabi ntdll)
add_dependencies(lxabi psdk)
if(NOT ARCH STREQUAL "ia64")
    add_dependencies(lxabi asm)
endif()
add_cd_file(TARGET lxabi DESTINATION reactos/system32 FOR all)
