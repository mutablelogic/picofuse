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

# MP3 through PacketVideo's decoder, from Android (vendored in
# third_party/pvmp3): C in .cpp files, compiled as C++, without its warnings
set(_pvmp3 ${CMAKE_SOURCE_DIR}/third_party/pvmp3)
file(GLOB _pvmp3_src ${_pvmp3}/src/*.cpp)
set_source_files_properties(${_pvmp3_src} PROPERTIES COMPILE_OPTIONS
    "-w;-fno-exceptions;-fno-rtti;-DOSCL_UNUSED_ARG(x)=(void)(x)")

picofuse_library(
    NAME picofuse-snd
    SOURCES ${_snd_src} mixer.c mp3.c player.c stream.c wave.c ${_pvmp3_src}
)

target_include_directories(picofuse-snd PRIVATE ${CMAKE_SOURCE_DIR}/include
    ${_pvmp3}/include ${_pvmp3}/src)
target_link_libraries(picofuse-snd PRIVATE picofuse-sys picofuse-hw)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(picofuse-snd PRIVATE m) # a pan's sinf and cosf
endif()
if(SDL3_FOUND)
    target_link_libraries(picofuse-snd PRIVATE PkgConfig::SDL3)
endif()

# For the tests: whether there's a sound backend
set_property(GLOBAL PROPERTY PICOFUSE_SND_SDL ${SDL3_FOUND})
