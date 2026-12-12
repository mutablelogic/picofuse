picofuse_executable(
    NAME sampler
    LIBRARIES picofuse-hw picofuse-snd
    SOURCES main.c
)
target_include_directories(sampler PRIVATE ${CMAKE_SOURCE_DIR}/include)
