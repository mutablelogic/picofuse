# JPEG through TJpgDec (vendored in third_party/tjpgd), with picofuse's
# configuration, tjpgdcnf.h, here
set(_tjpgd ${CMAKE_SOURCE_DIR}/third_party/tjpgd)

picofuse_library(
    NAME picofuse-pix
    SOURCES
        bitmap.c
        display.c
        gray4.c
        jpeg.c
        ${_tjpgd}/tjpgd.c
        mono.c
        poll.c
        rgb565.c
        rgb888.c
        rgba32.c
        xrgb8888.c
)

target_include_directories(picofuse-pix PRIVATE ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR} ${_tjpgd})
target_link_libraries(picofuse-pix PRIVATE picofuse-sys)
