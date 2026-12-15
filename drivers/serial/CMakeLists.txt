
if(ARCH STREQUAL "arm64")
    add_subdirectory(pl011)
endif()
add_subdirectory(serenum)
add_subdirectory(serial)
