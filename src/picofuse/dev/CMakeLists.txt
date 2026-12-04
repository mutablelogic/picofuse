
# SDL, a window on a Mac or Linux, with PICOFUSE_SDL: when it's on and SDL3 isn't
# found, a warning, and the stub, as when it's off. Host-only: on a board,
# pkg-config would find the host's own SDL3, for the wrong architecture.
set(_sdl_src sdl/stub.c)
if(PICOFUSE_SDL AND NOT DEFINED PICO_BOARD)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(SDL3 QUIET IMPORTED_TARGET sdl3)
    endif()
    if(SDL3_FOUND)
        message(STATUS "Found SDL3: enabling the SDL display backend")
        set(_sdl_src sdl/sdl.c sdl/hid.c)
    else()
        message(WARNING "SDL3 not found, so there are no SDL windows: install it, such as sdl3 (Homebrew), libsdl3-dev (Debian, Ubuntu) or SDL3-devel (Fedora), or configure with -D PICOFUSE_SDL=OFF")
    endif()
endif()

# DRM, the whole screen on Linux without a window system, with the kernel's own
# headers, and PICOFUSE_DRM: when it's on and they aren't found, a warning, and
# the stub, as when it's off
set(_drm_src drm/stub.c)
if(PICOFUSE_DRM AND NOT DEFINED PICO_BOARD AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    include(CheckIncludeFile)
    check_include_file(drm/drm_mode.h PICOFUSE_HAVE_DRM_UAPI)
    if(PICOFUSE_HAVE_DRM_UAPI)
        message(STATUS "Found the kernel's DRM headers: enabling the DRM display backend")
        set(_drm_src drm/drm.c)
    else()
        message(WARNING "The kernel's DRM headers (drm/drm_mode.h) not found, so there's no DRM display: install them, such as linux-libc-dev (Debian, Ubuntu), or configure with -D PICOFUSE_DRM=OFF")
    endif()
endif()

# The Presto's ST7701 and SD card slot - only on its own board, as they need the
# RP2350B's pins and the SDK's PIO and DMA
set(_presto_src pimoroni/presto/stub.c)
set(_presto_sdk)
if(PICO_BOARD STREQUAL "pimoroni_presto")
    set(_presto_src pimoroni/presto/presto.c pimoroni/presto/sdcard.c st7701/st7701.c)
    set(_presto_sdk LIBRARIES picosdk HEADERS pico_stdlib_headers)
endif()

picofuse_library(
    NAME picofuse-dev
    ${_presto_sdk}
    SOURCES
        bme280/bme280.c
        bme280/hid.c
        bme680/bme680.c
        bme680/hid.c
        ft6236/ft6236.c
        ft6236/hid.c
        ili9341/ili9341.c
        it8951/it8951.c
        lsm6ds3/hid.c
        lsm6ds3/lsm6ds3.c
        ltr559/hid.c
        ltr559/ltr559.c
        dbi/dbi.c
        dbi/display.c
        st7789/st7789.c
        tca9555/tca9555.c
        ssd1677/ssd1677.c
        uc8151/uc8151.c
        pimoroni/inkypack/inkypack.c
        pimoroni/picodisplay114/picodisplay.c
        pimoroni/picodisplay280/picodisplay28.c
        pimoroni/qwstpad/qwstpad.c
        ${_presto_src}
        stmpe610/stmpe610.c
        stmpe610/hid.c
        ${_sdl_src}
        ${_drm_src}
)

target_include_directories(picofuse-dev PRIVATE ${CMAKE_SOURCE_DIR}/include)
if(PICO_BOARD STREQUAL "pimoroni_presto")
    pico_generate_pio_header(picofuse-dev ${CMAKE_CURRENT_LIST_DIR}/st7701/st7701_timing.pio)
    pico_generate_pio_header(picofuse-dev ${CMAKE_CURRENT_LIST_DIR}/st7701/st7701_parallel.pio)
endif()
target_link_libraries(picofuse-dev PRIVATE picofuse-hw picofuse-hid picofuse-pix)
if(SDL3_FOUND)
    target_link_libraries(picofuse-dev PRIVATE PkgConfig::SDL3)
endif()
