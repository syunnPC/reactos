add_library(ntsurface STATIC surface.c compose.c)
add_dependencies(ntsurface psdk)

add_executable(ntsurface_test WIN32 EXCLUDE_FROM_ALL tests/surface.c tests/compose.c)
set_module_type(ntsurface_test nativecui)
target_link_libraries(ntsurface_test ntsurface)
add_importlibs(ntsurface_test ntdll)
add_dependencies(ntsurface_test psdk)
