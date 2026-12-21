
spec2def(dcomp.dll dcomp.spec ADD_IMPORTLIB)

list(APPEND SOURCE
    device.cpp
    surface.cpp
    runtime.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/dcomp_stubs.c)

add_library(dcomp MODULE
    ${SOURCE}
    ${CMAKE_CURRENT_BINARY_DIR}/dcomp.def)

set_module_type(dcomp win32dll)
target_link_libraries(dcomp wine wine_dll_canunload uuid dxguid dx10guid crtheap cppstl)
add_importlibs(dcomp combase ole32 gdi32 user32 advapi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET dcomp DESTINATION reactos/system32 FOR all)
add_dependencies(dcomp d3d_idl_headers psdk)

spec2def(coremessaging.dll coremessaging.spec ADD_IMPORTLIB)
add_library(coremessaging MODULE
    dispatcher.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/coremessaging.def)
set_module_type(coremessaging win32dll)
target_link_libraries(coremessaging wine_dll_canunload uuid crtheap cppstl)
add_importlibs(coremessaging combase ole32 user32 msvcrt kernel32 ntdll)
add_cd_file(TARGET coremessaging DESTINATION reactos/system32 FOR all)
add_dependencies(coremessaging d3d_idl_headers psdk)
