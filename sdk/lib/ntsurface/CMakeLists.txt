add_library(ntsurface STATIC surface.c compose.c display.c)
add_dependencies(ntsurface psdk)

add_executable(ntsurface_test WIN32 EXCLUDE_FROM_ALL tests/surface.c tests/compose.c)
set_module_type(ntsurface_test nativecui)
target_link_libraries(ntsurface_test ntsurface)
add_importlibs(ntsurface_test ntdll)
add_dependencies(ntsurface_test psdk)

add_executable(ntdisplay_test WIN32 EXCLUDE_FROM_ALL tests/display.c)
set_module_type(ntdisplay_test nativecui)
target_link_libraries(ntdisplay_test ntsurface)
add_importlibs(ntdisplay_test ntdll)
add_dependencies(ntdisplay_test psdk)
