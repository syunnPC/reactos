# SPDX-License-Identifier: GPL-2.0-or-later
add_library(rdpdisp MODULE rdpdisp.c)
set_module_type(rdpdisp kerneldll ENTRYPOINT DrvEnableDriver 12)
target_link_libraries(rdpdisp libcntpr)
add_importlibs(rdpdisp win32k)
add_dependencies(rdpdisp psdk)
add_cd_file(TARGET rdpdisp DESTINATION reactos/system32 FOR all)
