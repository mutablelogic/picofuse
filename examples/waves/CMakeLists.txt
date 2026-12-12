picofuse_executable(
    NAME waves
    LIBRARIES picofuse-hw picofuse-snd
    SOURCES main.c
)
target_include_directories(waves PRIVATE ${CMAKE_SOURCE_DIR}/include)
