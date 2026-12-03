# Volumes, with FAT through FatFs (vendored in third_party/fatfs), and LittleFS
# (the third_party/littlefs submodule), each with its option
set(_fs_sources volume.c file.c)
set(_fs_definitions)
set(_fs_includes)
if(PICOFUSE_FATFS)
    set(_fatfs ${CMAKE_SOURCE_DIR}/third_party/fatfs)
    list(APPEND _fs_sources fatfs.c ${_fatfs}/ff.c ${_fatfs}/ffunicode.c)
    list(APPEND _fs_definitions PICOFUSE_FATFS=1)
    # ffconf.h is here, not alongside ff.h
    list(APPEND _fs_includes ${_fatfs} ${CMAKE_CURRENT_SOURCE_DIR})
endif()
if(PICOFUSE_LITTLEFS)
    set(_littlefs ${CMAKE_SOURCE_DIR}/third_party/littlefs)
    list(APPEND _fs_sources littlefs.c ${_littlefs}/lfs.c ${_littlefs}/lfs_util.c)
    # Quiet, as mounting tries block sizes which aren't right; and its caches
    # are always given it, so it never allocates
    list(APPEND _fs_definitions PICOFUSE_LITTLEFS=1 LFS_NO_DEBUG LFS_NO_WARN LFS_NO_ERROR LFS_NO_MALLOC)
    list(APPEND _fs_includes ${_littlefs})
endif()

picofuse_library(
    NAME picofuse-fs
    SOURCES ${_fs_sources}
)

target_include_directories(picofuse-fs PRIVATE ${CMAKE_SOURCE_DIR}/include ${_fs_includes})
target_compile_definitions(picofuse-fs PRIVATE ${_fs_definitions})
target_link_libraries(picofuse-fs PRIVATE picofuse-hw picofuse-sys)
if(PICOFUSE_LITTLEFS)
    # Used only by its asserts
    set_source_files_properties(${_littlefs}/lfs.c PROPERTIES COMPILE_OPTIONS "-Wno-unused-function")
endif()
