add_executable(ntsh WIN32
    ntsh.c
    parse.c
    process.c
    console.c
    file.c
    system.c
    pnp.c
    registry.c)
set_module_type(ntsh nativecui)
target_link_libraries(ntsh ntcon rtl_vista smlib)
add_importlibs(ntsh ntdll)
add_dependencies(ntsh psdk)

add_executable(ntsh_test WIN32 EXCLUDE_FROM_ALL tests/parser.c parse.c)
set_module_type(ntsh_test nativecui)
add_importlibs(ntsh_test ntdll)
add_dependencies(ntsh_test psdk)
