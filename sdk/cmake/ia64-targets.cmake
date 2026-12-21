# SPDX-License-Identifier: GPL-2.0-or-later

add_subdirectory(sdk/lib/crt EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/pseh)
add_subdirectory(sdk/lib/nt)
add_subdirectory(sdk/lib/smlib)
add_subdirectory(sdk/lib/ntcon)
add_subdirectory(sdk/lib/ntsurface)

add_subdirectory(sdk/lib/apisets)
add_subdirectory(sdk/lib/rtl)
add_subdirectory(sdk/lib/uuid)
add_subdirectory(sdk/lib/cryptlib EXCLUDE_FROM_ALL)
add_subdirectory(subsystems/csr/csrlib)
include(ntoskrnl/ntdllsys.cmake)

# Keep the system DLLs below the IA-64 user address limit.
get_directory_property(dll_bases VARIABLES)
list(FILTER dll_bases INCLUDE REGEX "^baseaddress_")
foreach(base IN LISTS dll_bases)
    math(EXPR ${base} "${${base}} - 0x10400000000" OUTPUT_FORMAT HEXADECIMAL)
endforeach()
add_subdirectory(dll/ntdll)
add_subdirectory(modules/rostests/tests EXCLUDE_FROM_ALL)

add_subdirectory(base/applications/ntview)
add_subdirectory(base/system/ntcomp)
add_subdirectory(base/system/ntinit)
add_subdirectory(base/system/ntsh)
add_subdirectory(base/system/smss)
add_subdirectory(subsystems/elf)
add_subdirectory(subsystems/emu)
add_subdirectory(dll/win32/wow64)
add_subdirectory(dll/win32/wow64cpu)
add_subdirectory(dll/win32/wow64win)
add_subdirectory(subsystems/linux)
add_subdirectory(subsystems/posix)

add_custom_target(ia64_native_check
    COMMAND "${IA64_PYTHON}" "${IA64_PE_DIR}/tests/check.py" --native
            $<TARGET_FILE:ntdll>
            $<TARGET_FILE:ntinit> $<TARGET_FILE:ntsh> $<TARGET_FILE:ntsh_test>
            $<TARGET_FILE:smss> $<TARGET_FILE:psxss> $<TARGET_FILE:elfss>
            $<TARGET_FILE:lxabi>
            $<TARGET_FILE:psxtest> $<TARGET_FILE:psxcat>
            $<TARGET_FILE:ntalpc_test> $<TARGET_FILE:ntalpcview_test> $<TARGET_FILE:ntalpclist_test>
            $<TARGET_FILE:ntsync_test> $<TARGET_FILE:ntthread_test>
            $<TARGET_FILE:ntclone_test> $<TARGET_FILE:ntuserprocess_test>
            $<TARGET_FILE:ntimageexec_test> $<TARGET_FILE:ntimageexec_win32> $<TARGET_FILE:ntemudll>
            $<TARGET_FILE:ntelf_test> $<TARGET_FILE:ntelfprocess_test>
            $<TARGET_FILE:ntdisplay_test> $<TARGET_FILE:ntsurface_test>
    VERBATIM)

add_subdirectory(sdk/lib/cmlib EXCLUDE_FROM_ALL)
add_subdirectory(boot)

add_subdirectory(sdk/lib/cportlib)
add_subdirectory(sdk/lib/drivers/arbiter EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/drivers/csq EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/drivers/ntoskrnl_vista EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/ioevent EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/lsalib EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/poguid EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/rossym EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/wdmguid EXCLUDE_FROM_ALL)
add_subdirectory(dll/appcompat/apphelp EXCLUDE_FROM_ALL)
add_subdirectory(hal)
add_subdirectory(drivers/base/kdcom)
add_subdirectory(drivers/base/bootvid)
add_subdirectory(ntoskrnl)

add_custom_target(ia64_kernel_check
    COMMAND "${IA64_PYTHON}" "${IA64_PE_DIR}/tests/check.py" --kernel
            $<TARGET_FILE:ntoskrnl> $<TARGET_FILE:hal>
            $<TARGET_FILE:kdcom> $<TARGET_FILE:lfbbvid>
    VERBATIM)

add_subdirectory(sdk/lib/3rdparty/zlib EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/dmilib EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/drivers/aux_klib EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/drivers/hidparser EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/drivers/rtlver EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/drivers/sptilib EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/drivers/ucxstub EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/drivers/usbdex EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/drivers/wdf EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/fslib EXCLUDE_FROM_ALL)

add_subdirectory(base/system/autochk EXCLUDE_FROM_ALL)
add_subdirectory(dll/keyboard EXCLUDE_FROM_ALL)
add_subdirectory(media/nls EXCLUDE_FROM_ALL)
add_subdirectory(media/sdb EXCLUDE_FROM_ALL)
add_subdirectory(media/vgafonts EXCLUDE_FROM_ALL)

add_subdirectory(drivers/base/null EXCLUDE_FROM_ALL)
add_subdirectory(drivers/bus/acpi EXCLUDE_FROM_ALL)
add_subdirectory(drivers/bus/isapnp EXCLUDE_FROM_ALL)
add_subdirectory(drivers/bus/pci EXCLUDE_FROM_ALL)
add_subdirectory(drivers/crypto/ksecdd EXCLUDE_FROM_ALL)
add_subdirectory(drivers/filesystems/btrfs EXCLUDE_FROM_ALL)
add_subdirectory(drivers/filesystems/cdfs EXCLUDE_FROM_ALL)
add_subdirectory(drivers/filesystems/exfat EXCLUDE_FROM_ALL)
add_subdirectory(drivers/filesystems/fastfat EXCLUDE_FROM_ALL)
add_subdirectory(drivers/filesystems/fs_rec EXCLUDE_FROM_ALL)
add_subdirectory(drivers/filesystems/msfs EXCLUDE_FROM_ALL)
add_subdirectory(drivers/filesystems/npfs EXCLUDE_FROM_ALL)
add_subdirectory(drivers/filesystems/ntfs EXCLUDE_FROM_ALL)
add_subdirectory(drivers/hid EXCLUDE_FROM_ALL)
add_subdirectory(drivers/input/i8042prt EXCLUDE_FROM_ALL)
add_subdirectory(drivers/input/kbdclass EXCLUDE_FROM_ALL)
add_subdirectory(drivers/input/mouclass EXCLUDE_FROM_ALL)
add_subdirectory(drivers/serial/serial EXCLUDE_FROM_ALL)
add_subdirectory(drivers/setup/blue EXCLUDE_FROM_ALL)
add_subdirectory(drivers/storage/class EXCLUDE_FROM_ALL)
add_subdirectory(drivers/storage/ide EXCLUDE_FROM_ALL)
add_subdirectory(drivers/storage/mountmgr EXCLUDE_FROM_ALL)
add_subdirectory(drivers/storage/partmgr EXCLUDE_FROM_ALL)
add_subdirectory(drivers/storage/port EXCLUDE_FROM_ALL)
add_subdirectory(drivers/usb EXCLUDE_FROM_ALL)
add_subdirectory(drivers/wmi EXCLUDE_FROM_ALL)

add_subdirectory(sdk/lib/3rdparty/freetype EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/3rdparty/libwine EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/delayimp EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/dxguid EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/vcruntime EXCLUDE_FROM_ALL)

add_subdirectory(dll/3rdparty/libpng EXCLUDE_FROM_ALL)
add_subdirectory(dll/win32/advapi32 EXCLUDE_FROM_ALL)
add_subdirectory(dll/win32/advapi32_vista EXCLUDE_FROM_ALL)
add_subdirectory(dll/win32/kernel32 EXCLUDE_FROM_ALL)
add_subdirectory(dll/win32/lpk EXCLUDE_FROM_ALL)
add_subdirectory(dll/win32/msvcrt EXCLUDE_FROM_ALL)
add_subdirectory(dll/win32/psapi EXCLUDE_FROM_ALL)
add_subdirectory(dll/win32/rpcrt4 EXCLUDE_FROM_ALL)
add_subdirectory(dll/win32/usp10 EXCLUDE_FROM_ALL)
add_subdirectory(dll/win32/dwmapi EXCLUDE_FROM_ALL)
add_subdirectory(dll/win32/version EXCLUDE_FROM_ALL)
add_subdirectory(dll/win32/ws2_32 EXCLUDE_FROM_ALL)
add_subdirectory(dll/win32/ws2help EXCLUDE_FROM_ALL)

add_subdirectory(subsystems/csr/csrss EXCLUDE_FROM_ALL)
add_subdirectory(subsystems/csr/csrsrv EXCLUDE_FROM_ALL)
add_subdirectory(subsystems/win/basesrv EXCLUDE_FROM_ALL)

add_subdirectory(win32ss EXCLUDE_FROM_ALL)
add_subdirectory(win32ss/drivers/displays/framebuf EXCLUDE_FROM_ALL)
add_subdirectory(win32ss/drivers/font/ftfd EXCLUDE_FROM_ALL)
add_subdirectory(win32ss/drivers/miniport/gop EXCLUDE_FROM_ALL)
add_subdirectory(win32ss/drivers/videoprt EXCLUDE_FROM_ALL)
add_subdirectory(win32ss/gdi/gdi32 EXCLUDE_FROM_ALL)
add_subdirectory(win32ss/gdi/gdi32_vista EXCLUDE_FROM_ALL)
add_subdirectory(win32ss/reactx/dxg EXCLUDE_FROM_ALL)
add_subdirectory(win32ss/reactx/dxgthk EXCLUDE_FROM_ALL)
add_subdirectory(win32ss/user/imm32 EXCLUDE_FROM_ALL)
add_subdirectory(win32ss/user/user32 EXCLUDE_FROM_ALL)
add_subdirectory(win32ss/user/user32_vista EXCLUDE_FROM_ALL)
add_subdirectory(win32ss/user/winsrv EXCLUDE_FROM_ALL)

add_subdirectory(sdk/lib/3rdparty/adns EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/3rdparty/symcrypt EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/atl EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/conutils EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/cpprt EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/crtheap EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/pathcch EXCLUDE_FROM_ALL)
add_subdirectory(sdk/lib/tdilib EXCLUDE_FROM_ALL)

add_subdirectory(drivers/network/afd EXCLUDE_FROM_ALL)
add_subdirectory(drivers/network/dd/e1000 EXCLUDE_FROM_ALL)
add_subdirectory(drivers/network/ndis EXCLUDE_FROM_ALL)
add_subdirectory(drivers/network/tcpip EXCLUDE_FROM_ALL)
add_subdirectory(drivers/network/tdi EXCLUDE_FROM_ALL)

add_subdirectory(dll/3rdparty/libjpeg EXCLUDE_FROM_ALL)
add_subdirectory(dll/3rdparty/libtiff EXCLUDE_FROM_ALL)
add_subdirectory(dll/3rdparty/mbedtls EXCLUDE_FROM_ALL)
add_subdirectory(dll/nls/normaliz EXCLUDE_FROM_ALL)
add_subdirectory(win32ss/printing/base/winspool EXCLUDE_FROM_ALL)
target_include_directories(winspool PRIVATE win32ss/printing/include)
foreach(module
        advpack bcrypt browseui combase comctl32 comdlg32 coml2 crypt32 cryptnet
        cryptui dbghelp devmgr dnsapi fmifs gdiplus ieframe imagehlp iphlpapi kernelbase
        lsasrv mlang mpr msafd msgina msimg32 msv1_0 mswsock netapi32 newdev
        ole32 oleaut32 powrprof propsys samlib samsrv secur32 setupapi shcore
        shdocvw shell32 shlwapi snmpapi urlmon userenv uxtheme windowscodecs
        wininet winmm wintrust wshtcpip)
    add_subdirectory(dll/win32/${module} EXCLUDE_FROM_ALL)
endforeach()

add_subdirectory(base/services/dhcpcsvc EXCLUDE_FROM_ALL)
add_subdirectory(base/services/rpcss EXCLUDE_FROM_ALL)
add_subdirectory(base/system/lsass EXCLUDE_FROM_ALL)
add_subdirectory(base/system/services EXCLUDE_FROM_ALL)
add_subdirectory(base/system/winlogon EXCLUDE_FROM_ALL)
add_subdirectory(base/shell/cmd EXCLUDE_FROM_ALL)
add_subdirectory(base/shell/explorer EXCLUDE_FROM_ALL)
add_subdirectory(base/shell/filebrowser EXCLUDE_FROM_ALL)
add_subdirectory(base/shell/rshell EXCLUDE_FROM_ALL)
add_subdirectory(base/applications/calc EXCLUDE_FROM_ALL)
add_subdirectory(base/applications/cmdutils/whoami EXCLUDE_FROM_ALL)
add_subdirectory(base/applications/notepad EXCLUDE_FROM_ALL)
add_subdirectory(base/applications/taskmgr EXCLUDE_FROM_ALL)
foreach(module arp ipconfig netstat nslookup ping route tracert)
    add_subdirectory(base/applications/network/${module} EXCLUDE_FROM_ALL)
endforeach()

add_subdirectory(boot/minwin EXCLUDE_FROM_ALL)
