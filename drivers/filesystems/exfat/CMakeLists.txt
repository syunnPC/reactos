add_library(exfat MODULE
    directory.c
    driver.c
    file.c
    volume.c
    exfat.rc)

set_module_type(exfat kernelmodedriver)
target_link_libraries(exfat ${PSEH_LIB} memcmp)
add_importlibs(exfat ntoskrnl hal)
add_cd_file(TARGET exfat DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_registry_inf(exfat_reg.inf)
