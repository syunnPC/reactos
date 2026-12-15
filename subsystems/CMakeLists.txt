
add_subdirectory(csr)
add_subdirectory(elf)
if(ARCH STREQUAL "i386" OR ARCH STREQUAL "amd64" OR ARCH STREQUAL "arm64")
    add_subdirectory(linux)
endif()
add_subdirectory(mvdm)
add_subdirectory(posix)
add_subdirectory(win)
