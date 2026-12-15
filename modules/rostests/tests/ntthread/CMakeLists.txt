add_executable(ntthread_test WIN32 EXCLUDE_FROM_ALL ntthread.c)
set_module_type(ntthread_test nativecui)
add_importlibs(ntthread_test ntdll)
add_dependencies(ntthread_test psdk)
