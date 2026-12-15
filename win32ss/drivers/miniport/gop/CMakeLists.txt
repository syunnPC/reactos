add_library(gopmp MODULE gopmp.c gopmp.rc)
set_module_type(gopmp kernelmodedriver)
add_importlibs(gopmp videoprt ntoskrnl hal)
