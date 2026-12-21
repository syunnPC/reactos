# Include immediately before add_minwin_image in a Win32 image. The existing
# image helper adds dependencies for all entries in drivers and system_files.
set(net_drivers ndis e1000 tdi tcpip afd)
set(net_modules ws2_32 msafd mswsock wshtcpip dnsapi dnsrslvr iphlpapi dhcpcsvc
    ping ipconfig netstat arp tracert route nslookup)
if(TARGET ws2help)
    list(APPEND net_modules ws2help)
endif()

# Only standalone profiles need the DHCP launcher.
if(NOT MINWIN_FEATURE_SERVICES)
    list(APPEND net_modules mwdhcp)
    list(APPEND registry ${CMAKE_CURRENT_LIST_DIR}/desktop/dhcp.inf)
endif()
if(NOT MINWIN_FEATURE_SERVICES AND NOT TARGET mwdhcp)
    set(dhcp_src ${REACTOS_SOURCE_DIR}/base/services/dhcpcsvc)
    set(dhcp_bin ${REACTOS_BINARY_DIR}/base/services/dhcpcsvc)
    file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/mwdhcp.c CONTENT [=[
#include <rosdhcp.h>
extern HANDLE hStopEvent, hAdapterStateChangedEvent;

int WINAPI WinMain(HINSTANCE Instance, HINSTANCE Previous, LPSTR Command, int Show)
{
    hStopEvent = CreateEventW(NULL, TRUE, FALSE, L"Global\\MinWinDhcp");
    if (!hStopEvent || GetLastError() == ERROR_ALREADY_EXISTS)
        return 1;
    hAdapterStateChangedEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!hAdapterStateChangedEvent || !init_client())
        return 1;
    InitRpc();
    if (!StartAdapterDiscovery(hStopEvent))
        return 1;
    dispatch(hStopEvent);
    return 0;
}
    ]=])
    get_directory_property(dhcp_sources DIRECTORY ${dhcp_src} DEFINITION SOURCE)
    list(TRANSFORM dhcp_sources PREPEND "${dhcp_src}/")
    set_source_files_properties(${dhcp_bin}/dhcpcsvc_c.c ${dhcp_bin}/dhcpcsvc_s.c PROPERTIES GENERATED TRUE)
    add_executable(mwdhcp WIN32 EXCLUDE_FROM_ALL ${CMAKE_CURRENT_BINARY_DIR}/mwdhcp.c
        ${dhcp_sources} ${dhcp_bin}/dhcpcsvc_c.c ${dhcp_bin}/dhcpcsvc_s.c)
    target_include_directories(mwdhcp PRIVATE ${dhcp_src}/include ${dhcp_bin} ${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl)
    add_dependencies(mwdhcp dhcpcsvc)
    set_module_type(mwdhcp win32gui)
    target_link_libraries(mwdhcp oldnames ${PSEH_LIB})
    add_importlibs(mwdhcp ws2_32 rpcrt4 iphlpapi advapi32 msvcrt kernel32 ntdll)
endif()

list(APPEND drivers ${net_drivers})
list(APPEND system_files ${net_modules})
foreach(module IN LISTS net_drivers)
    list(APPEND files "reactos/system32/drivers/$<TARGET_FILE_NAME:${module}>=$<TARGET_FILE:${module}>")
endforeach()
foreach(module IN LISTS net_modules)
    list(APPEND files "reactos/system32/$<TARGET_FILE_NAME:${module}>=$<TARGET_FILE:${module}>")
endforeach()
foreach(name hosts networks protocol services)
    list(APPEND files "reactos/system32/drivers/etc/${name}=${REACTOS_SOURCE_DIR}/media/drivers/etc/${name}")
endforeach()
list(REMOVE_DUPLICATES files)

# Reuse the installed Winsock catalogs, including packed binary protocol items.
set(tcp_inf ${REACTOS_SOURCE_DIR}/media/inf/nettcpip.inf)
set(nic_inf ${REACTOS_SOURCE_DIR}/drivers/network/dd/e1000/nete1000.inf)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${tcp_inf} ${nic_inf})
file(READ ${tcp_inf} tcp_data)
string(REPLACE "\\\n" "" tcp_data "${tcp_data}")
string(REGEX MATCHALL "\nHKLM,[^\n]+" net_entries "${tcp_data}")
list(JOIN net_entries "" net_data)
file(STRINGS ${nic_inf} nic_ids REGEX "^%IntelE1000_")
foreach(line IN LISTS nic_ids)
    string(REGEX REPLACE ".*DEV_" "" id "${line}")
    set(key "SYSTEM\\CurrentControlSet\\Control\\CriticalDeviceDatabase\\PCI#VEN_8086&DEV_${id}")
    string(APPEND net_data "\nHKLM,\"${key}\",\"Service\",0,\"e1000\""
        "\nHKLM,\"${key}\",\"ClassGUID\",0,\"{4D36E972-E325-11CE-BFC1-08002BE10318}\"")
endforeach()
file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/netsetup.inf CONTENT "[AddReg]${net_data}\n")
list(APPEND registry ${REACTOS_SOURCE_DIR}/drivers/network/afd/afd_reg.inf
    ${CMAKE_CURRENT_BINARY_DIR}/netsetup.inf ${CMAKE_CURRENT_LIST_DIR}/net.inf)
