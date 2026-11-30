# Text with pix's Spleen 8x16 font: in a window on a host, or on a Presto
if(PICOFUSE_FONTS AND (NOT DEFINED PICO_BOARD OR PICO_BOARD STREQUAL "pimoroni_presto"))
    picofuse_executable(
        NAME text
        LIBRARIES picofuse-hw picofuse-hid picofuse-pix picofuse-dev
        SOURCES main.c
    )
    target_include_directories(text PRIVATE ${CMAKE_SOURCE_DIR}/include)
    if(PICO_BOARD STREQUAL "pimoroni_presto")
        target_compile_definitions(text PRIVATE TEXT_PRESTO=1)
    endif()
endif()
