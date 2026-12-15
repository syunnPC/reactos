remove_definitions(-D_WIN32_WINNT=0x502)
add_definitions(-D_WIN32_WINNT=0x602 -DNTDDI_VERSION=0x06020000)

add_library(nvme MODULE
    controller.c
    nvme.c
    scsi.c
    nvme.rc)

set_module_type(nvme kernelmodedriver)
add_importlibs(nvme storport ntoskrnl hal)
add_cd_file(TARGET nvme DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(nvme nvme.inf)
add_registry_inf(nvme_reg.inf)
