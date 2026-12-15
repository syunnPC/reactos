
list(APPEND SOURCE
    fatx.c
    vfatxlib.c
    vfatxlib.h)

add_library(vfatxlib STATIC ${SOURCE})
add_pch(vfatxlib vfatxlib.h SOURCE)
if(NOT ARCH STREQUAL "ia64")
    target_link_libraries(vfatxlib chkstk)
endif()
add_dependencies(vfatxlib psdk)
