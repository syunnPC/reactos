# The 5.2 configuration normally omits Vista API libraries.
if(DLL_EXPORT_VERSION LESS 0x600)
    add_subdirectory(${REACTOS_SOURCE_DIR}/dll/win32/dwmapi ${REACTOS_BINARY_DIR}/dll/win32/dwmapi)
endif()

add_executable(dwm WIN32 dwm.c compose.c)
set_module_type(dwm win32gui UNICODE)
add_importlibs(dwm user32 gdi32 advapi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET dwm DESTINATION reactos/system32 FOR all)

add_executable(glassdemo WIN32 EXCLUDE_FROM_ALL glassdemo.c)
set_module_type(glassdemo win32gui UNICODE)
add_importlibs(glassdemo dwmapi user32 gdi32 msvcrt kernel32)

add_executable(aerotheme WIN32 EXCLUDE_FROM_ALL aerotheme.c)
set_module_type(aerotheme win32gui UNICODE)
add_importlibs(aerotheme uxtheme user32 msvcrt kernel32)
