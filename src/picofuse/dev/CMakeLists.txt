
# SDL support - host-only. pkg-config always searches the host's own
# library paths regardless of cross-compilation, so on a Pico build this
# would otherwise "find" and try to link against the host's native SDL2
# (wrong ABI/arch entirely) - and SDL2 makes no sense on Pico anyway, with
# no windowing system to speak of.
if(NOT DEFINED PICO_BOARD)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(SDL2 QUIET IMPORTED_TARGET sdl2)
    endif()
endif()
if(SDL2_FOUND)
    message(STATUS "Found SDL2: enabling SDL display backend")
    set(_sdl_src sdl/sdl.c sdl/hid.c)
else()
    if(PICOFUSE_REQUIRE_DISPLAYS AND NOT DEFINED PICO_BOARD)
        message(FATAL_ERROR "SDL2 not found, and PICOFUSE_REQUIRE_DISPLAYS is on: install it, such as sdl2-compat (Homebrew) or libsdl2-dev (Debian, Ubuntu)")
    endif()
    message(STATUS "SDL2 not found: SDL display backend disabled")
    set(_sdl_src sdl/stub.c)
endif()

# DRM/KMS display backend - Linux only, with the kernel's own headers, which
# some distributions don't install with their C library's
set(_drm_src drm/stub.c)
if(NOT DEFINED PICO_BOARD AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    include(CheckIncludeFile)
    check_include_file(drm/drm_mode.h PICOFUSE_HAVE_DRM_UAPI)
    if(PICOFUSE_HAVE_DRM_UAPI)
        message(STATUS "Found the kernel's DRM headers: enabling DRM display backend")
        set(_drm_src drm/drm.c)
    elseif(PICOFUSE_REQUIRE_DISPLAYS)
        message(FATAL_ERROR "The kernel's DRM headers (drm/drm_mode.h) not found, and PICOFUSE_REQUIRE_DISPLAYS is on: install them, such as linux-libc-dev (Debian, Ubuntu)")
    else()
        message(STATUS "The kernel's DRM headers (drm/drm_mode.h) not found: DRM display backend disabled")
    endif()
endif()

# The Presto's ST7701 - only on its own board, as it needs the RP2350B's pins
# and the SDK's PIO and DMA
set(_presto_src pimoroni/presto_stub.c)
set(_presto_sdk)
if(PICO_BOARD STREQUAL "pimoroni_presto")
    set(_presto_src pimoroni/presto.c st7701/st7701.c)
    set(_presto_sdk LIBRARIES picosdk HEADERS pico_stdlib_headers)
endif()

picofuse_library(
    NAME picofuse-dev
    ${_presto_sdk}
    SOURCES
        bme680/bme680.c
        ft6236/ft6236.c
        ft6236/hid.c
        ili9341/ili9341.c
        dbi/dbi.c
        dbi/display.c
        st7789/st7789.c
        uc8151/uc8151.c
        pimoroni/inkypack.c
        pimoroni/picodisplay.c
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
if(SDL2_FOUND)
    target_link_libraries(picofuse-dev PRIVATE PkgConfig::SDL2)
endif()
