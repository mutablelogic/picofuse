picofuse_executable(
    NAME tone
    LIBRARIES picofuse-hw picofuse-snd
    SOURCES main.c
)
target_include_directories(tone PRIVATE ${CMAKE_SOURCE_DIR}/include)
