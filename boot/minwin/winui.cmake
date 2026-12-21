# Include from a MinWin desktop image before add_minwin_image.
if(NOT TARGET dcomp OR NOT TARGET d3d11)
    message(STATUS "MinWin composition requires DLL_EXPORT_VERSION >= 0x603")
    return()
endif()

foreach(module dcomp coremessaging d3d11 dxgi d2d1 dwrite combase mscoree d3dwine
               d3d10 d3d10_1 d3d10core d3dcompiler_47 opengl32
               gdi32_vista user32_vista ucrtbase xmllite mscms oleacc shfolder uiautomationcore)
    list(APPEND system_files ${module})
    list(APPEND files "reactos/system32/$<TARGET_FILE_NAME:${module}>=$<TARGET_FILE:${module}>")
endforeach()
list(REMOVE_DUPLICATES files)
list(APPEND registry ${CMAKE_CURRENT_LIST_DIR}/winui.inf)
