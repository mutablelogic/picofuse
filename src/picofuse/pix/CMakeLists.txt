# Each font is its own object, so a program links only those it draws with
set(_pix_fonts)
if(PICOFUSE_FONTS)
    set(_pix_fonts fonts/spleen_8x16.c)
endif()

picofuse_library(
    NAME picofuse-pix
    SOURCES
        bitmap.c
        display.c
        font.c
        ${_pix_fonts}
        mono.c
        poll.c
        rgb565.c
        rgb888.c
        rgba32.c
        xrgb8888.c
)

target_include_directories(picofuse-pix PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(picofuse-pix PRIVATE picofuse-sys)
