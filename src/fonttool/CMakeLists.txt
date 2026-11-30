# fonttool: turns a font file into C, as a pix_font_t - a host program, as the
# testrunner is, which the build doesn't run: fonts are checked in as C
if(NOT DEFINED PICO_BOARD)
    add_executable(fonttool main.c bdf.c c.c)
    target_compile_options(fonttool PRIVATE -Wall -Wextra)
    install(PROGRAMS $<TARGET_FILE:fonttool> DESTINATION bin)
endif()
