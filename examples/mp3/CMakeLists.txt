picofuse_executable(
    NAME mp3
    LIBRARIES picofuse-hw picofuse-snd
    SOURCES main.c
)
target_include_directories(mp3 PRIVATE ${CMAKE_SOURCE_DIR}/include)

# clip.mp3 as a C array, clip_mp3.h, in the build directory
set(_clip ${CMAKE_CURRENT_SOURCE_DIR}/clip.mp3)
set(_clip_h ${CMAKE_CURRENT_BINARY_DIR}/clip_mp3.h)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_clip})
file(READ ${_clip} _hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _hex "${_hex}")
file(SIZE ${_clip} _size)
file(WRITE ${_clip_h}.tmp
    "static const unsigned char _clip_mp3[] = {${_hex}};\n"
    "static const unsigned int _clip_mp3_len = ${_size};\n")
configure_file(${_clip_h}.tmp ${_clip_h} COPYONLY) # file(COPY_FILE) needs CMake 3.21
target_include_directories(mp3 PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
