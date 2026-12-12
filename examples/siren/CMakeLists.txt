picofuse_executable(
    NAME siren
    LIBRARIES picofuse-hw picofuse-snd
    SOURCES main.c
)
target_include_directories(siren PRIVATE ${CMAKE_SOURCE_DIR}/include)
