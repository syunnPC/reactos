add_library(ntcon STATIC
    keyboard.c
    layout.c
    ntcon.c)
target_link_libraries(ntcon PRIVATE rtl_vista)
add_dependencies(ntcon psdk)
