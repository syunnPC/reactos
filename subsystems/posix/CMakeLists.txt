add_executable(psxss WIN32 EXCLUDE_FROM_ALL psxss.c ../sbserver.c)
set_module_type(psxss nativecui)
target_link_libraries(psxss smlib)
add_importlibs(psxss ntdll)
add_dependencies(psxss psdk)
add_cd_file(TARGET psxss DESTINATION reactos/system32 FOR all)

add_library(psxrt STATIC EXCLUDE_FROM_ALL runtime.c file.c path.c stdio.c process.c spawn.c
    pthread.c signal.c poll.c termios.c)
add_dependencies(psxrt psdk)
target_link_libraries(psxrt smlib ntcon rtl_vista)

function(add_posix_program target)
    add_executable(${target} EXCLUDE_FROM_ALL ${ARGN})
    set_module_type(${target} module ENTRYPOINT NtProcessStartup 4)
    set_subsystem(${target} posix)
    target_include_directories(${target} BEFORE PRIVATE ${REACTOS_SOURCE_DIR}/subsystems/posix/include)
    target_link_libraries(${target} psxrt)
    add_importlibs(${target} ntdll)
    add_dependencies(${target} psdk)
endfunction()

add_posix_program(psxtest tests/client.c tests/runtime.c)
add_posix_program(psxcat tests/cat.c)
