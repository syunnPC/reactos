spec2def(hal.dll hal.spec ADD_IMPORTLIB)

add_library(hal MODULE
    acpi.c
    dma.c
    fdt.c
    firmware.c
    gic.c
    init.c
    irql.c
    map.c
    pci.c
    ../common/pci/host.c
    ../common/pci/pciaml.c
    ../common/pci/pcires.c
    ../common/pci/pnp.c
    pcifw.c
    pciplan.c
    processor.c
    resource.c
    runtime.S
    startup.S
    timer.c
    hal.rc
    ${CMAKE_CURRENT_BINARY_DIR}/hal.def)

target_include_directories(hal PRIVATE ../common/pci ${REACTOS_SOURCE_DIR}/sdk/include/reactos/edk2)
target_compile_definitions(hal PRIVATE _NTHALDLL_ _NTHAL_)
target_compile_options(hal PRIVATE $<$<COMPILE_LANGUAGE:C>:-mgeneral-regs-only>)
target_link_libraries(hal cportlib)
add_importlibs(hal ntoskrnl)
add_dependencies(hal psdk bugcodes)
set_module_type(hal kerneldll ENTRYPOINT HalInitSystem 8)
add_cd_file(TARGET hal DESTINATION reactos/system32 NO_CAB FOR all)
