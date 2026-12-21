
# The boot images and ISO options are shared with the installation media.
foreach(option ISO_COMMON_OPTIONS ISO_BOOT_OPTIONS ISO_BOOT_FILES_OPTIONS ISO_LAYOUT_OPTIONS ISO_HYBRID_DEPENDS)
    get_directory_property(${option} DIRECTORY ${REACTOS_SOURCE_DIR}/boot DEFINITION ${option})
endforeach()

set(MINWIN_LINUX_ROOTFS "" CACHE PATH "Staged Linux filesystem for MinWin media")
set(boot_dir ${REACTOS_BINARY_DIR}/boot)
set(ramdisk_image liveimg.iso)
set(debug_options "/DEBUG /DEBUGPORT=COM1 /BAUDRATE=115200 /SOS")
if(ARCH STREQUAL "arm64" OR ARCH STREQUAL "ia64")
    set(direct_boot FALSE)
    # The firmware console and serial debugger share one UART.
    set(serial_title "Console on COM1")
    set(serial_options "/NODEBUG /MINWINCONSOLE=COM1")
else()
    set(direct_boot TRUE)
    set(serial_title "Console on COM2, Debug on COM1 115200")
    set(serial_options "${debug_options} /MINWINCONSOLE=COM2")
endif()

macro(add_minwin_entry id title options)
    string(APPEND boot_entries "${id}=\"ReactOS MinWin (${title})\"\n")
    string(APPEND boot_sections "\n[${id}]\nBootType=Windows2003\n"
        "SystemPath=${boot_device}\\reactos\n"
        "Options=${boot_options}/FASTDETECT /DETECTHAL /MININT${extra_boot_options}${options}\n")
endmacro()

function(add_minwin_profiles prefix title boot_device boot_options)
    add_minwin_entry(${prefix} "${title}" "")
    add_minwin_entry(${prefix}_Debug "${title}, Debug, COM1 115200" " ${debug_options}")
    add_minwin_entry(${prefix}_Serial "${title}, ${serial_title}" " ${serial_options}")
    add_minwin_entry(${prefix}_JIS "${title}, Japanese keyboard" " /MINWINKEYBOARD=JIS")

    if(TARGET intelg6)
        add_minwin_entry(${prefix}_SafeVideo "${title}, Firmware display" " /MINWINSAFEVIDEO")
    endif()

    set(boot_entries "${boot_entries}" PARENT_SCOPE)
    set(boot_sections "${boot_sections}" PARENT_SCOPE)
endfunction()

set(boot_files "${boot_dir}/empty")
set(files
    "reactos/reactos.bmp=${REACTOS_SOURCE_DIR}/base/system/userinit/res/rosbitmap.bmp"
    "reactos/TEMP=${boot_dir}/empty"
    "reactos/AppPatch/drvmain.sdb=${REACTOS_BINARY_DIR}/media/sdb/drvmain.sdb"
    "reactos/winsxs/manifests/systemcompatible.manifest=${CMAKE_CURRENT_SOURCE_DIR}/systemcompatible.manifest"
    "reactos/vgafonts.cab=${REACTOS_BINARY_DIR}/media/vgafonts/vgafonts.cab")

if(TARGET isoboot)
    list(APPEND boot_files
        "loader/isoboot.bin=${boot_dir}/freeldr/bootsect/isoboot.bin"
        "loader/freeldr.sys=${boot_dir}/freeldr/freeldr/freeldr.sys"
        "loader/rosload.exe=$<TARGET_FILE:rosload>")
    list(APPEND loaders isoboot freeldr rosload)
endif()
if(TARGET efisys)
    get_directory_property(EFI_PLATFORM_ID DIRECTORY ${REACTOS_SOURCE_DIR}/boot DEFINITION EFI_PLATFORM_ID)
    list(APPEND boot_files
        "loader/efisys.bin=${boot_dir}/efisys.bin"
        "efi/boot/boot${EFI_PLATFORM_ID}.efi=$<TARGET_FILE:uefildr>")
    list(APPEND loaders efisys uefildr)
endif()

set(system_files
    ntoskrnl hal kdcom lfbbvid
    ntdll smss autochk ntinit ntsh ntview elfss psxss ntdisplay_test)
foreach(module lxabi ntkrnlmp halacpi halaacpi halapic halmacpi halmp)
    if(TARGET ${module})
        list(APPEND system_files ${module})
    endif()
endforeach()
if(SARCH STREQUAL "pc98")
    set(video pc98bvid)
elseif(SARCH STREQUAL "xbox")
    set(video xboxbvid)
elseif(TARGET bootvid)
    set(video bootvid)
else()
    set(video lfbbvid)
endif()
list(APPEND files "reactos/system32/bootvid.dll=$<TARGET_FILE:${video}>")

# Native keyboard layout tables and NLS data, including generated code pages.
get_property(layouts DIRECTORY ${REACTOS_SOURCE_DIR}/dll/keyboard PROPERTY BUILDSYSTEM_TARGETS)
list(FILTER layouts INCLUDE REGEX "^kbd[a-z0-9]+$")
get_property(nls GLOBAL PROPERTY LIVECD_FILE_LIST)
list(FILTER nls INCLUDE REGEX "^reactos/system32/[^/]+\\.nls=")
list(APPEND files ${nls})
foreach(module IN LISTS system_files layouts)
    list(APPEND files "reactos/system32/$<TARGET_FILE_NAME:${module}>=$<TARGET_FILE:${module}>")
endforeach()

set(drivers
    pci isapnp wmilib wdfldr wdf01000
    blue null ksecdd serial
    i8042prt kbdclass mouclass
    hidclass hidparse hidusb kbdhid mouhid
    usbd usbport usbuhci usbohci usbehci usbhub usbccgp usbstor
    ucx01000 usbxhci usbhub3
    atapi pciidex scsiport buslogic
    classpnp disk cdrom partmgr mountmgr ramdisk
    fs_rec fastfat ntfs cdfs btrfs npfs msfs)
if(TARGET intelg6)
    list(APPEND drivers videoprt intelg6)
endif()
if(ENABLE_UNIATA)
    list(APPEND drivers uniata)
else()
    list(APPEND drivers pciide)
endif()
foreach(driver acpi legide nvme exfat pl011)
    if(TARGET ${driver})
        list(APPEND drivers ${driver})
    endif()
endforeach()
if(TARGET nvme)
    list(APPEND drivers storport)
endif()
foreach(driver IN LISTS drivers)
    list(APPEND files "reactos/system32/drivers/$<TARGET_FILE_NAME:${driver}>=$<TARGET_FILE:${driver}>")
endforeach()

# UniATA also uses the pciide service name.
set(services ${drivers} pciide)
set(inf_names ${services})
list(TRANSFORM inf_names APPEND "_reg.inf")
get_property(driver_infs GLOBAL PROPERTY REGISTRY_INF_LIST)
foreach(inf IN LISTS driver_infs)
    get_filename_component(name ${inf} NAME)
    if(name IN_LIST inf_names)
        list(APPEND registry ${inf})
        list(APPEND driver_registrations ${name})
    endif()
endforeach()

include(hardware.cmake)
list(PREPEND registry ${CMAKE_CURRENT_BINARY_DIR}/hardware.inf)
list(APPEND registry ${CMAKE_CURRENT_SOURCE_DIR}/minwin.inf)
function(add_minwin_image target)
    set(image ${REACTOS_BINARY_DIR}/${target}.iso)
    set(image_dir ${CMAKE_CURRENT_BINARY_DIR}/${target})
    file(MAKE_DIRECTORY "${image_dir}")
    set(boot_entries "")
    set(boot_sections "")
    add_minwin_profiles(MinWin "RAM disk" "ramdisk(0)" "/RDPATH=${ramdisk_image} /RDEXPORTASCD ")
    if(direct_boot)
        add_minwin_profiles(MinWin_Direct "Direct boot" "" "")
    endif()
    configure_file(${CMAKE_CURRENT_FUNCTION_LIST_DIR}/freeldr.ini.in ${image_dir}/freeldr.ini @ONLY NEWLINE_STYLE UNIX)
    list(APPEND boot_files "freeldr.ini=${image_dir}/freeldr.ini")

    set(hives)
    if(NOT "win32k" IN_LIST ARGN)
        list(APPEND system_files ntcomp)
        list(APPEND registry ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/native.inf)
        list(APPEND files "reactos/system32/$<TARGET_FILE_NAME:ntcomp>=$<TARGET_FILE:ntcomp>")
    endif()
    if(TARGET isoboot)
        set(hybrid COMMAND native-isohybrid -b ${boot_dir}/freeldr/bootsect/isombr.bin -t 0x96 ${image})
    endif()

    foreach(hive system software default sam security)
        list(APPEND hives ${image_dir}/${hive})
        list(APPEND files "reactos/system32/config/${hive}=${image_dir}/${hive}")
    endforeach()
    if("mwdesk" IN_LIST ARGN OR "winlogon" IN_LIST ARGN)
        list(APPEND files "Users/Default/NTUSER.DAT=${image_dir}/default")
    endif()
    add_custom_command(
        OUTPUT ${hives}
        COMMAND native-mkhive -h:SYSTEM,SOFTWARE,DEFAULT,SAM,SECURITY -d:${image_dir} ${registry}
        DEPENDS native-mkhive ${registry}
        VERBATIM)
    add_custom_target(${target}_hives DEPENDS ${hives})

    set(notices)
    set(destinations)
    foreach(document NOTICE COPYING COPYING.LIB CREDITS)
        string(TOLOWER "${document}" key)
        list(APPEND destinations "${key}")
        list(APPEND notices "${document}=${REACTOS_SOURCE_DIR}/${document}")
    endforeach()
    list(APPEND notices
        "reactos/licenses/libpng.txt=${REACTOS_SOURCE_DIR}/dll/3rdparty/libpng/docs/LICENSE"
        "reactos/licenses/libxml2.txt=${REACTOS_SOURCE_DIR}/sdk/lib/3rdparty/libxml2/COPYING"
        "reactos/licenses/lwip.txt=${REACTOS_SOURCE_DIR}/drivers/network/tcpip/lwip/COPYING"
        "reactos/licenses/zlib.txt=${REACTOS_SOURCE_DIR}/sdk/lib/3rdparty/zlib/LICENSE")

    # Keep the system files on the outer ISO only for direct boot.
    set(live_image ${image_dir}/${ramdisk_image})
    set(live_manifest ${image_dir}/liveimg.$<CONFIG>.lst)
    set(live_entries ${files} ${notices})
    if(MINWIN_LINUX_ROOTFS AND "elfss" IN_LIST system_files)
        file(REAL_PATH "${MINWIN_LINUX_ROOTFS}" rootfs)
        if(NOT EXISTS "${rootfs}/usr/share/doc/NOTICE.linux.txt")
            message(FATAL_ERROR "MINWIN_LINUX_ROOTFS requires package and license attributions in usr/share/doc/NOTICE.linux.txt")
        endif()
        file(GLOB_RECURSE linux_files LIST_DIRECTORIES FALSE RELATIVE "${rootfs}" CONFIGURE_DEPENDS "${rootfs}/*")
        foreach(path IN LISTS linux_files)
            string(TOLOWER "${path}" key)
            if(key MATCHES "^reactos/" OR key IN_LIST destinations OR path MATCHES "=")
                message(FATAL_ERROR "Invalid or conflicting Linux image path: ${path}")
            endif()
            list(APPEND destinations "${key}")
            file(REAL_PATH "${rootfs}/${path}" source)
            cmake_path(IS_PREFIX rootfs "${source}" NORMALIZE inside)
            if(NOT inside OR NOT EXISTS "${source}" OR IS_DIRECTORY "${source}")
                message(FATAL_ERROR "Stage the Linux file or symlink target inside the rootfs: ${path}")
            endif()
            list(APPEND live_entries "${path}=${source}")
        endforeach()
        if(NOT "etc/hosts" IN_LIST destinations)
            list(APPEND live_entries "etc/hosts=${REACTOS_SOURCE_DIR}/media/drivers/etc/hosts")
        endif()
    endif()
    list(JOIN live_entries "\n" live_files)
    file(GENERATE OUTPUT ${live_manifest} CONTENT "${live_files}\n")
    if(direct_boot)
        set(files ${live_entries})
    else()
        set(files ${notices})
    endif()
    list(APPEND files "${ramdisk_image}=${live_image}")
    list(PREPEND files ${boot_files})
    list(JOIN files "\n" file_list)
    set(manifest ${image_dir}/${target}.$<CONFIG>.lst)
    file(GENERATE OUTPUT ${manifest} CONTENT "${file_list}\n")
    add_custom_target(${target}
        BYPRODUCTS ${live_image}
        COMMAND native-mkisofs -quiet -o ${live_image}
            ${ISO_COMMON_OPTIONS} ${ISO_LAYOUT_OPTIONS} -path-list ${live_manifest}
        COMMAND native-mkisofs -quiet -o ${image}
            ${ISO_COMMON_OPTIONS} ${ISO_BOOT_OPTIONS} ${ISO_BOOT_FILES_OPTIONS} ${ISO_LAYOUT_OPTIONS}
            -path-list ${manifest}
        ${hybrid}
        DEPENDS native-mkisofs ${ISO_HYBRID_DEPENDS} ${target}_hives
        VERBATIM)
    add_dependencies(${target} ${loaders} ${system_files} ${video} ${drivers} ${layouts} gen_nls vgafonts compatdb ${ARGN})
endfunction()

add_minwin_image(minwin)
add_subdirectory(win32)
add_subdirectory(desktop)
include(features.cmake)
