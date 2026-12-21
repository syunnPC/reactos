if(NOT ARCH MATCHES "^(amd64|i386|arm64|ia64)$")
    return()
endif()

# Extend the Win32 payload in this directory only. The hives and both ISO
# manifests are generated separately by add_minwin_image.
foreach(var files registry windows display_drivers)
    get_directory_property(${var} DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../win32 DEFINITION ${var})
endforeach()

set(rosapps ${REACTOS_SOURCE_DIR}/modules/rosapps)
if(NOT TARGET vfddrv)
    # Build the scratch volume driver privately. Its rosapps subdirectory
    # also registers the driver and service for the full installation CDs.
    set(vfd_sources vfddbg.c vfddev.c vfddrv.c vfdfmt.c vfdimg.c vfdioctl.c
        vfdlink.c vfdmnt.c vfdpnp.c vfdrdwr.c vfddrv.rc)
    list(TRANSFORM vfd_sources PREPEND "${rosapps}/drivers/vfd/")
    add_library(vfddrv MODULE EXCLUDE_FROM_ALL ${vfd_sources})
    target_include_directories(vfddrv PRIVATE ${rosapps}/include/vfd)
    set_module_type(vfddrv kernelmodedriver)
    add_importlibs(vfddrv ntoskrnl hal)
    set_target_properties(vfddrv PROPERTIES OUTPUT_NAME "vfd")
endif()
list(APPEND files "reactos/system32/drivers/vfd.sys=$<TARGET_FILE:vfddrv>")
list(APPEND registry ${rosapps}/drivers/vfd/vfd_reg.inf)

add_executable(mwuser EXCLUDE_FROM_ALL mwuser.c)
set_module_type(mwuser win32cui UNICODE)
target_include_directories(mwuser PRIVATE ${REACTOS_SOURCE_DIR}/dll/win32/msgina)
add_importlibs(mwuser advapi32 msvcrt kernel32)
add_dependencies(mwuser psdk)

add_executable(mwdesk WIN32 EXCLUDE_FROM_ALL mwdesk.c accounts.c ${REACTOS_SOURCE_DIR}/base/services/appinfo/broker.c userprof.c volume.c mwlogon.c mwlogon.rc
    ${rosapps}/lib/vfdlib/vfdfat.c)
target_include_directories(mwdesk PRIVATE ${rosapps}/include/vfd ${REACTOS_SOURCE_DIR}/dll/win32/msgina)
set_module_type(mwdesk win32gui UNICODE ENTRYPOINT SessionMain 0)
target_link_libraries(mwdesk ntcon smlib)
add_importlibs(mwdesk user32 gdi32 advapi32 bcrypt msvcrt kernel32 ntdll)
add_dependencies(mwdesk psdk)

set(desktop
    consent appinfo rosbrand whoami mbedtls taskmgr calc notepad cmd
    rshell browseui shdocvw shell32 shlwapi shcore comctl32 comdlg32
    ole32 oleaut32 combase coml2 kernelbase_ros uxtheme setupapi
    psapi mpr winspool winmm userenv netapi32 secur32 schannel rsaenh
    crypt32 wininet winhttp jsproxy normaliz bcrypt iphlpapi dhcpcsvc
    msimg32 samlib powrprof fmifs devmgr newdev cryptnet cryptui
    wintrust imagehlp dbghelp ieframe mlang urlmon advpack propsys
    windowscodecs libpng libjpeg libtiff)
if(DLL_EXPORT_VERSION GREATER_EQUAL 0x600)
    list(APPEND desktop gdiplus)
endif()
if(TARGET lxdesktop AND NOT "lxdesktop" IN_LIST windows)
    list(APPEND desktop lxdesktop)
endif()
if(TARGET lxapp AND NOT "lxapp" IN_LIST windows)
    list(APPEND desktop lxapp)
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
    add_link("${name}" "shell:system\\${program}.exe" ICON_INDEX 0 ${ARGN})
    set(link "${CMAKE_CURRENT_BINARY_DIR}/${name}.lnk")
    set_property(TARGET minwin_desktop_links APPEND PROPERTY SOURCES "${link}")
    list(APPEND files
        "Users/Default/Desktop/${name}.lnk=${link}"
        "Users/Default/Start Menu/${name}.lnk=${link}"
        "Users/Default/Start Menu/Programs/${name}.lnk=${link}")
    set(files "${files}" PARENT_SCOPE)
endfunction()

add_desktop_link("Switch User" mwuser CMDLINE_ARGS switch)
add_desktop_link("Lock" mwuser CMDLINE_ARGS lock)
add_desktop_link("Log Off" mwuser CMDLINE_ARGS logoff)
add_desktop_link("Local Users and Groups" control CMDLINE_ARGS usrmgr.cpl)
add_desktop_link("Lock Workstation" rundll32 CMDLINE_ARGS "user32.dll,LockWorkStation")
add_desktop_link("Sign Out" shutdown CMDLINE_ARGS "/l")
add_desktop_link("Command Prompt" cmd)
add_desktop_link("Task Manager" taskmgr)
add_desktop_link("Notepad" notepad)
add_desktop_link("Calculator" calc)
if(TARGET lxdesktop)
    add_desktop_link("Linux Desktop (Weston)" lxdesktop)
endif()
if(TARGET lxapp)
    add_desktop_link("Wayland Terminal" lxapp)
    add_desktop_link("Weston Flower" lxapp CMDLINE_ARGS weston-flower)
    add_desktop_link("Weston Simple SHM" lxapp CMDLINE_ARGS weston-simple-shm)
endif()
foreach(folder "Users/Default/AppData/Local/Temp" "Users/Default/AppData/Roaming" "Users/Default/Documents" "Users/Default/Start Menu/Programs/Startup"
               "Users/Public/Desktop" "ProgramData/Start Menu/Programs/Startup")
    list(APPEND files "${folder}=${boot_dir}/empty")
endforeach()

# Keep file associations and non-client metrics in sync with the system hives.
set(bootdata ${REACTOS_SOURCE_DIR}/boot/bootdata)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${bootdata}/hivecls.inf ${bootdata}/hivedef.inf)
file(STRINGS ${bootdata}/hivecls.inf classes
    REGEX [[^HKCR,"(Folder|Directory|Drive|cplfile|[.](cpl|exe|txt|lnk)|exefile|txtfile|lnkfile)(\\|")]])
file(READ ${bootdata}/hivedef.inf defaults)
string(REPLACE "\\\n" "" defaults "${defaults}")
string(REGEX MATCHALL "HKCU, *\"Control Panel\\\\Desktop\\\\WindowMetrics\"[^\n]+" metrics "${defaults}")
string(REGEX MATCHALL "HKCU, *\"Control Panel\\\\(Appearance|Current|Colors)[^\n]*" appearance "${defaults}")
list(JOIN appearance "\n" appearance)
file(STRINGS ${bootdata}/hivedef.inf scheme_names REGEX "^DESKTOP_SCHEME_[0-9]+=")
foreach(entry IN LISTS scheme_names)
    if(entry MATCHES [[^([^=]+)="(.*)"$]])
        string(REPLACE "%${CMAKE_MATCH_1}%" "${CMAKE_MATCH_2}" appearance "${appearance}")
    endif()
endforeach()
file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/appearance.inf CONTENT "[AddReg]\n${appearance}\n")
list(FILTER classes EXCLUDE REGEX "%CPLFILE_OPENWITH%")
list(JOIN classes "\n" classes)
list(JOIN metrics "\n" metrics)
file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/defaults.inf CONTENT "[AddReg]\n${classes}\n${metrics}\n")
list(APPEND registry
    ${CMAKE_CURRENT_BINARY_DIR}/defaults.inf
    ${CMAKE_CURRENT_SOURCE_DIR}/desktop.inf
    ${CMAKE_CURRENT_SOURCE_DIR}/https.inf
    ${bootdata}/caroots.inf)
list(APPEND desktop explorer vfddrv minwin_desktop_links)
# Import SCM definitions from the installation hives, with just the installed
# services in the svchost groups. Display strings are localized by setup.
set(service_data "[AddReg]")
foreach(entry IN LISTS entries)
    if(entry MATCHES [[\\Control\\Lsa"]] OR
       entry MATCHES [[\\Services\\(EventLog|Rpcss|PlugPlay|DcomLaunch|SamSs|Appinfo)(\\|")]])
        if(NOT entry MATCHES [[,"(DisplayName|Description)",[^,]+,%]])
            string(APPEND service_data "${entry}")
        endif()
    endif()
endforeach()
file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/services.inf CONTENT "${service_data}\n")

macro(add_desktop_stack)
    if(MINWIN_FEATURE_SERVICES)
        set(stack winlogon msgina userinit services lsass lsasrv samsrv msv1_0
            svchost rpcss dcomlaunch eventlog umpnpmgr net netmsg usrmgr control
            rundll32 shutdown reg sc ntmarta themeui desk sysdm ncpa timedate
            intl main appwiz powercfg mmsys inetcpl access hdwwiz console w32time gdiplus)
        list(APPEND registry ${REACTOS_BINARY_DIR}/boot/minwin/desktop/services.inf
            ${REACTOS_BINARY_DIR}/boot/minwin/desktop/appearance.inf
            ${REACTOS_SOURCE_DIR}/boot/minwin/desktop/logon.inf)
        list(FILTER files EXCLUDE REGEX "/(Switch User|Lock|Log Off)[.]lnk=")
        if(MINWIN_FEATURE_TERMSRV)
            list(APPEND registry ${REACTOS_SOURCE_DIR}/boot/minwin/desktop/termsrv.inf)
        endif()
        if(MINWIN_FEATURE_SEAMLESS)
            list(APPEND registry ${REACTOS_SOURCE_DIR}/boot/minwin/desktop/surface.inf)
        endif()
    else()
        set(stack mwdesk mwuser)
        list(FILTER files EXCLUDE REGEX "/(Local Users and Groups|Lock Workstation|Sign Out)[.]lnk=")
    endif()
    foreach(module IN LISTS stack)
        list(APPEND files "reactos/system32/$<TARGET_FILE_NAME:${module}>=$<TARGET_FILE:${module}>")
    endforeach()
    list(APPEND modules ${stack})
endmacro()

function(add_desktop_image)
    set(MINWIN_FEATURE_SERVICES ON)
    set(MINWIN_FEATURE_TERMSRV ON)
    set(MINWIN_FEATURE_SEAMLESS ON)
    set(extra_boot_options " /PERSIST")
    add_desktop_stack()
    include(../net.cmake)
    include(../dwm.cmake)
    include(../termsrv.cmake)
    include(../emu.cmake)
    include(../winui.cmake)
    list(APPEND system_files snmpapi)
    list(APPEND files "reactos/system32/$<TARGET_FILE_NAME:snmpapi>=$<TARGET_FILE:snmpapi>")
    list(REMOVE_DUPLICATES files)
    add_minwin_image(minwin_desktop ${modules} ${windows} ${display_drivers} ${desktop})
endfunction()
add_desktop_image()
