
include_directories(
    ${CMAKE_CURRENT_BINARY_DIR}
    ${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl)

add_rpc_files(server ${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl/sam.idl)
spec2def(samsrv.dll samsrv.spec ADD_IMPORTLIB)

# Use the workstation security template when setup is not run on a live image.
set(template ${REACTOS_SOURCE_DIR}/media/inf/defltwk.inf)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${template})
file(STRINGS ${template} privileges REGEX "^Se[A-Za-z]+(Privilege|LogonRight) *=")
set(assignments "")
foreach(line IN LISTS privileges)
    string(REGEX MATCH "^Se[A-Za-z]+(Privilege|LogonRight)" privilege "${line}")
    string(REGEX MATCHALL "S-1-[0-9-]+" trustees "${line}")
    foreach(sid IN LISTS trustees)
        string(APPEND assignments "    { L\"${sid}\", L\"${privilege}\" },\n")
    endforeach()
endforeach()
file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/privileges.inc CONTENT "${assignments}")

list(APPEND SOURCE
    alias.c
    database.c
    display.c
    domain.c
    group.c
    registry.c
    samrpc.c
    samsrv.c
    security.c
    setup.c
    user.c
    utils.c
    samsrv.h
    ${CMAKE_CURRENT_BINARY_DIR}/sam_s.c
    ${CMAKE_CURRENT_BINARY_DIR}/samsrv_stubs.c)

add_library(samsrv MODULE
    ${SOURCE}
    samsrv.rc
    ${CMAKE_CURRENT_BINARY_DIR}/samsrv.def)

set_module_type(samsrv win32dll UNICODE)
target_link_libraries(samsrv wine ${PSEH_LIB})
add_importlibs(samsrv rpcrt4 advapi32 msvcrt kernel32 ntdll)
add_pch(samsrv samsrv.h SOURCE)
add_cd_file(TARGET samsrv DESTINATION reactos/system32 FOR all)
