find_program(AERO_PYTHON NAMES python3 python REQUIRED)
set(aero_rc ${CMAKE_CURRENT_BINARY_DIR}/aero.rc)
add_custom_command(OUTPUT ${aero_rc}
    COMMAND ${AERO_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/generate.py ${CMAKE_CURRENT_BINARY_DIR}
    DEPENDS generate.py aero.ini aero.rc.in
    VERBATIM)
add_library(aero.msstyles MODULE ${aero_rc})
set_module_type(aero.msstyles module)
add_dependencies(aero.msstyles xdk)
set_target_properties(aero.msstyles PROPERTIES SUFFIX "")
add_cd_file(TARGET aero.msstyles DESTINATION reactos/Resources/Themes/Aero FOR livecd)
