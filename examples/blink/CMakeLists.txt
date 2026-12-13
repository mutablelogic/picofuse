picofuse_executable(
    NAME blink
    LIBRARIES picofuse-hw
    SOURCES main.c
)
target_include_directories(blink PRIVATE ${CMAKE_SOURCE_DIR}/include)
