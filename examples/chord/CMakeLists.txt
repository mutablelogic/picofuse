picofuse_executable(
    NAME chord
    LIBRARIES picofuse-hw picofuse-snd
    SOURCES main.c
)
target_include_directories(chord PRIVATE ${CMAKE_SOURCE_DIR}/include)
