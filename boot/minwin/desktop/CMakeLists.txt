if(NOT ARCH MATCHES "^(amd64|i386)$")
    return()
endif()

# Extend the Win32 payload in this directory only. The hives and both ISO
# manifests are generated separately by add_minwin_image.
foreach(var files registry windows display_drivers)
    get_directory_property(${var} DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../win32 DEFINITION ${var})
endforeach()

add_executable(mwdesk WIN32 EXCLUDE_FROM_ALL mwdesk.c)
set_module_type(mwdesk win32gui UNICODE ENTRYPOINT SessionMain 0)
target_link_libraries(mwdesk ntcon smlib)
add_importlibs(mwdesk user32 gdi32 advapi32 kernel32 ntdll)
add_dependencies(mwdesk psdk)

set(desktop
    mwdesk taskmgr calc notepad cmd
    rshell browseui shdocvw shell32 shlwapi shcore comctl32 comdlg32
    ole32 oleaut32 combase coml2 kernelbase_ros uxtheme setupapi
    psapi mpr winspool winmm userenv netapi32 secur32 crypt32
    wininet normaliz bcrypt iphlpapi dhcpcsvc
    msimg32 samlib powrprof fmifs devmgr newdev cryptnet cryptui
    wintrust imagehlp dbghelp ieframe mlang urlmon advpack propsys
    windowscodecs libpng libjpeg libtiff)
if(DLL_EXPORT_VERSION GREATER_EQUAL 0x600)
    list(APPEND desktop gdiplus)
endif()
if(TARGET lxdesktop AND NOT "lxdesktop" IN_LIST windows)
    list(APPEND desktop lxdesktop)
endif()
foreach(module IN LISTS desktop)
    list(APPEND files "reactos/system32/$<TARGET_FILE_NAME:${module}>=$<TARGET_FILE:${module}>")
endforeach()
list(APPEND files "reactos/explorer.exe=$<TARGET_FILE:explorer>")

get_property(controls GLOBAL PROPERTY LIVECD_FILE_LIST)
list(FILTER controls INCLUDE REGEX "^reactos/winsxs/.*microsoft[.]windows[.]common-controls_")
list(APPEND files ${controls})

add_custom_target(minwin_desktop_links)
function(add_desktop_link name program)
    add_link("${name}" "shell:system\\${program}.exe" ICON_INDEX 0)
    set(link "${CMAKE_CURRENT_BINARY_DIR}/${name}.lnk")
    set_property(TARGET minwin_desktop_links APPEND PROPERTY SOURCES "${link}")
    list(APPEND files
        "Users/Default/Desktop/${name}.lnk=${link}"
        "Users/Default/Start Menu/${name}.lnk=${link}"
        "Users/Default/Start Menu/Programs/${name}.lnk=${link}")
    set(files "${files}" PARENT_SCOPE)
endfunction()

add_desktop_link("Command Prompt" cmd)
add_desktop_link("Task Manager" taskmgr)
add_desktop_link("Notepad" notepad)
add_desktop_link("Calculator" calc)
if(TARGET lxdesktop)
    add_desktop_link("Linux Desktop (Weston)" lxdesktop)
endif()
foreach(folder "Users/Default/Documents" "Users/Default/Start Menu/Programs/Startup"
               "Users/Public/Desktop" "ProgramData/Start Menu/Programs/Startup")
    list(APPEND files "${folder}=${boot_dir}/empty")
endforeach()

# Keep file associations and non-client metrics in sync with the system hives.
set(bootdata ${REACTOS_SOURCE_DIR}/boot/bootdata)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${bootdata}/hivecls.inf ${bootdata}/hivedef.inf)
file(STRINGS ${bootdata}/hivecls.inf classes
    REGEX [[^HKCR,"(Folder|Directory|Drive|[.](exe|txt|lnk)|exefile|txtfile|lnkfile)(\\|")]])
file(READ ${bootdata}/hivedef.inf defaults)
string(REPLACE "\\\n" "" defaults "${defaults}")
string(REGEX MATCHALL "HKCU, *\"Control Panel\\\\Desktop\\\\WindowMetrics\"[^\n]+" metrics "${defaults}")
list(JOIN classes "\n" classes)
list(JOIN metrics "\n" metrics)
file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/defaults.inf CONTENT "[AddReg]\n${classes}\n${metrics}\n")
list(APPEND registry ${CMAKE_CURRENT_BINARY_DIR}/defaults.inf ${CMAKE_CURRENT_SOURCE_DIR}/desktop.inf)
add_minwin_image(minwin_desktop ${windows} ${display_drivers} ${desktop} explorer minwin_desktop_links)
