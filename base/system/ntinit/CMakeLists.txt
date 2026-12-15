
add_executable(ntinit WIN32 ntinit.c ntinit.rc)
set_module_type(ntinit nativecui)
target_link_libraries(ntinit smlib)
add_importlibs(ntinit ntdll)
add_dependencies(ntinit psdk)

add_executable(ntinit_test WIN32 EXCLUDE_FROM_ALL tests/shell.c)
set_module_type(ntinit_test nativecui)
target_link_libraries(ntinit_test nt)
add_importlibs(ntinit_test ntdll)
add_dependencies(ntinit_test psdk)
