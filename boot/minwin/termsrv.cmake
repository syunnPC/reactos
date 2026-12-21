# SPDX-License-Identifier: GPL-2.0-or-later
foreach(module termsrv qwinsta wtsapi32 rdpdisp)
    list(APPEND system_files ${module})
    list(APPEND files "reactos/system32/$<TARGET_FILE_NAME:${module}>=$<TARGET_FILE:${module}>")
endforeach()
list(REMOVE_DUPLICATES files)
list(APPEND registry ${CMAKE_CURRENT_LIST_DIR}/termsrv.inf)
