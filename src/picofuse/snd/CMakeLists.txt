# On a Pico, out through I2S. On a Mac or Linux, through SDL3, with
# PICOFUSE_SDL: when it's on and SDL3 isn't found, a warning, and the stub, as
# when it's off. Host-only: on a board, pkg-config would find the host's own
# SDL3, for the wrong architecture.
if(DEFINED PICO_BOARD)
    set(_snd_src pico/output.c)
else()
    set(_snd_src stub/output.c)
    if(PICOFUSE_SDL)
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(SDL3 QUIET IMPORTED_TARGET sdl3)
        endif()
        if(SDL3_FOUND)
            message(STATUS "Found SDL3: enabling the SDL sound backend")
            set(_snd_src sdl/output.c)
        else()
            message(WARNING "SDL3 not found, so there's no sound: install it, such as sdl3 (Homebrew), libsdl3-dev (Debian, Ubuntu) or SDL3-devel (Fedora), or configure with -D PICOFUSE_SDL=OFF")
        endif()
    endif()
endif()

picofuse_library(
    NAME picofuse-snd
    SOURCES ${_snd_src} mixer.c wave.c
)

target_include_directories(picofuse-snd PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(picofuse-snd PRIVATE picofuse-sys picofuse-hw)
if(SDL3_FOUND)
    target_link_libraries(picofuse-snd PRIVATE PkgConfig::SDL3)
endif()

# For the tests: whether there's a sound backend
set_property(GLOBAL PROPERTY PICOFUSE_SND_SDL ${SDL3_FOUND})
