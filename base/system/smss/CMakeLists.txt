
include_directories(${REACTOS_SOURCE_DIR}/sdk/include/reactos/subsys)

list(APPEND SOURCE
    crashdmp.c
    pagefile.c
    sminit.c
    smloop.c
    smsbapi.c
    smsessn.c
    smsubsys.c
    smutil.c
    smss.c
    smss.h)

add_executable(smss WIN32 ${SOURCE} smss.rc)
target_link_libraries(smss nt ${PSEH_LIB} smlib)
set_module_type(smss nativecui)
add_importlibs(smss ntdll)
add_pch(smss smss.h SOURCE)
add_cd_file(TARGET smss DESTINATION reactos/system32 FOR all)

add_executable(smtest WIN32 EXCLUDE_FROM_ALL tests/server.c)
set_module_type(smtest nativecui)
target_link_libraries(smtest smlib)
add_importlibs(smtest ntdll)
add_dependencies(smtest psdk)

function(add_sm_test_image child subsystem number)
    add_executable(${child} WIN32 EXCLUDE_FROM_ALL tests/child.c)
    set_module_type(${child} nativecui)
    if(MSVC)
        set_subsystem(${child} ${subsystem})
    else()
        set_subsystem(${child} ${number})
    endif()
    add_importlibs(${child} ntdll)
    add_dependencies(${child} psdk)
    add_dependencies(smtest ${child})
endfunction()

add_sm_test_image(smfirst posix 7)
add_sm_test_image(smsecond efi_application 10)
add_sm_test_image(smmissing efi_boot_service_driver 11)
