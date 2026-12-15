add_executable(ntsync_test WIN32 EXCLUDE_FROM_ALL ntsync.c)
set_module_type(ntsync_test nativecui)
add_importlibs(ntsync_test ntdll)
add_dependencies(ntsync_test psdk)
