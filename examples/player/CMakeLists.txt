picofuse_executable(
    NAME player
    LIBRARIES picofuse-hw picofuse-snd
    SOURCES main.c
)
target_include_directories(player PRIVATE ${CMAKE_SOURCE_DIR}/include)
# tcp:address:port and http:// URLs; on a Pico with Wi-Fi, WIFI_SSID,
# WIFI_PASSWORD and PLAYER_URL from the environment
target_link_libraries(player PRIVATE picofuse-net)
if(DEFINED PICO_BOARD AND NOT "$ENV{PLAYER_URL}" STREQUAL "")
    target_compile_definitions(player PRIVATE
        WIFI_SSID="$ENV{WIFI_SSID}"
        WIFI_PASSWORD="$ENV{WIFI_PASSWORD}"
        PLAYER_URL="$ENV{PLAYER_URL}")
endif()

# examples/mp3/clip.mp3 as a C array, clip_mp3.h, in the build directory
set(_clip ${CMAKE_SOURCE_DIR}/examples/mp3/clip.mp3)
set(_clip_h ${CMAKE_CURRENT_BINARY_DIR}/clip_mp3.h)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_clip})
file(READ ${_clip} _hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _hex "${_hex}")
file(SIZE ${_clip} _size)
file(WRITE ${_clip_h}.tmp
    "static const unsigned char _clip_mp3[] = {${_hex}};\n"
    "static const unsigned int _clip_mp3_len = ${_size};\n")
configure_file(${_clip_h}.tmp ${_clip_h} COPYONLY) # file(COPY_FILE) needs CMake 3.21
target_include_directories(player PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
