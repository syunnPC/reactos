
add_subdirectory(bochs)
if(ARCH STREQUAL "i386" OR ARCH STREQUAL "amd64")
    add_subdirectory(intelg6)
endif()
add_subdirectory(vbe)
add_subdirectory(vga)
#add_subdirectory(vga_new)
add_subdirectory(vmx_svga)

if(TARGET uefildr)
    add_subdirectory(gop EXCLUDE_FROM_ALL)
endif()

if(ARCH STREQUAL "i386")
    add_subdirectory(pc98vid)
    add_subdirectory(xboxvmp)
endif()
