cmake_minimum_required(VERSION 3.20)

# Logic if building for a Pico board
if(DEFINED PICO_BOARD)
    set(PICO_SDK_PATH
        "${CMAKE_CURRENT_LIST_DIR}/third_party/pico-sdk"
        CACHE PATH "Path to the Pico SDK used for Pico builds")
    # Load the Pico SDK toolchain before project() selects compilers.
    include(${PICO_SDK_PATH}/pico_sdk_init.cmake)
endif()

# On a Mac, build for the major version of macOS, and not exactly the version
# that's running, which is the default for Apple's compiler but not for GCC: the
# linker warns about every object that's newer than what it's linked into.
# Override with CMAKE_OSX_DEPLOYMENT_TARGET or MACOSX_DEPLOYMENT_TARGET.
if(CMAKE_HOST_APPLE AND NOT DEFINED PICO_BOARD
        AND NOT CMAKE_OSX_DEPLOYMENT_TARGET AND NOT DEFINED ENV{MACOSX_DEPLOYMENT_TARGET})
    execute_process(COMMAND sw_vers -productVersion
        OUTPUT_VARIABLE _macos OUTPUT_STRIP_TRAILING_WHITESPACE)
    string(REGEX REPLACE "^([0-9]+).*$" "\\1.0" _macos "${_macos}")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "${_macos}" CACHE STRING
        "Oldest version of macOS to build for" FORCE)
endif()

project(picofuse C CXX ASM)

# Wi-Fi, on a board which has it, where its header sets PICO_CYW43_SUPPORTED, and on
# Linux, through NetworkManager, where libsystemd's found. It's on by default, and
# does nothing elsewhere.
option(PICOFUSE_WIFI "Enable Wi-Fi on boards with a CYW43" ON)
option(PICOFUSE_USB "Enable USB support" OFF)
option(PICOFUSE_STDIO_USB "Enable standard input and output over USB on a Pico, without PICOFUSE_USB" ON)
option(PICOFUSE_STDIO_USB_RESET "With PICOFUSE_STDIO_USB, picotool can reboot a Pico into BOOTSEL, or run what's in flash, over USB" ON)
option(PICOFUSE_BOOTSEL_DRIVE "With PICOFUSE_STDIO_USB_RESET, BOOTSEL shows its USB drive when picotool reboots into it, which a Mac then says wasn't ejected" OFF)
set(PICOFUSE_STDIO_USB_CONNECT_TIMEOUT_MS 1000 CACHE STRING
    "How long standard input and output over USB waits for a terminal when it starts, or 0")
# A board's tests run over USB alone, with no debug probe: testrunner loads each
# with this picotool, and reads its output from the board's USB serial port
set(PICOFUSE_TEST_PICOTOOL "" CACHE FILEPATH
    "picotool, to run a board's tests over USB rather than through a debug probe")
if(PICOFUSE_TEST_PICOTOOL AND DEFINED PICO_BOARD AND (NOT PICOFUSE_STDIO_USB OR PICOFUSE_USB))
    # Its output's over USB standard I/O, which these leave out
    message(FATAL_ERROR "PICOFUSE_TEST_PICOTOOL needs PICOFUSE_STDIO_USB, without PICOFUSE_USB")
endif()
if(PICOFUSE_TEST_PICOTOOL AND PICOFUSE_STDIO_USB_CONNECT_TIMEOUT_MS LESS 10000)
    # Time for testrunner to find and open the port, once the test's started, so
    # what it writes first isn't dropped
    set(PICOFUSE_STDIO_USB_CONNECT_TIMEOUT_MS 10000)
endif()
option(PICOFUSE_BLUETOOTH "Enable Bluetooth support" OFF)
# A host's displays: on, they're built, and their libraries are required; off,
# they're left out. SDL on a Mac or Linux, and DRM on Linux; boards have neither.
option(PICOFUSE_SDL "SDL windows on a Mac or Linux, which need SDL3" ON)
option(PICOFUSE_DRM "The whole screen through DRM on Linux, which needs the kernel's headers" ON)
# Filesystems for volumes on block devices (fs/volume.h): FAT through FatFs,
# and LittleFS
option(PICOFUSE_FATFS "FAT filesystems, through FatFs" ON)
option(PICOFUSE_LITTLEFS "LittleFS filesystems" ON)

# Logic if building for a Pico board
if(DEFINED PICO_BOARD)
    pico_sdk_init()
    include(${CMAKE_CURRENT_LIST_DIR}/cmake/picosdk_bundle.cmake)
    set(_picosdk_targets
        hardware_adc
        hardware_dma
        hardware_flash
        hardware_gpio
        hardware_i2c
        hardware_pio
        hardware_pwm
        hardware_spi
        hardware_uart
        hardware_watchdog
        pico_multicore
        pico_bit_ops
        pico_divider
        pico_double
        pico_int64_ops
        pico_float
        pico_malloc
        pico_mem_ops
        pico_mbedtls
        pico_atomic
        pico_cxx_options
        pico_standard_binary_info
        pico_standard_link
        pico_sync
        pico_rand
        pico_printf
        pico_crt0
        pico_runtime_init
        pico_thread_local
        pico_stdio_rtt
    )


    # PSRAM on an RP2350, which the SDK sets up as it starts, where the board
    # has it - see sys_mem_psram()
    if(PICO_PLATFORM MATCHES "^rp2350")
        list(APPEND _picosdk_targets hardware_psram)
    endif()

    if(PICO_CYW43_SUPPORTED)
        if(PICOFUSE_WIFI)
            list(APPEND _picosdk_targets pico_cyw43_arch_lwip_threadsafe_background)
            # hw/pico/wifi.c (compiled instead of the stub only when both
            # PICOFUSE_WIFI and PICO_CYW43_SUPPORTED hold - see its own
            # CMakeLists.txt) exposes _hw_wifi_poll() for init.c's
            # hw_poll() to call; this define lets init.c see it's there.
            add_compile_definitions(PICOFUSE_WIFI=1)
        else()
            list(APPEND _picosdk_targets pico_cyw43_arch_none)
        endif()
        add_compile_definitions(PICO_CYW43_SUPPORTED=1)
    endif()

    # Standard input and output over USB (sys/pico/stdio_usb.c), with TinyUSB as a
    # device. It's left out with PICOFUSE_USB, which has the one USB controller
    # for a host, and then sys_stdio_usb is the UART.
    # TinyUSB's device stack, with the SDK's CDC descriptors, but not its
    # pico_stdio_usb driver, as sys_stdio_usb is picofuse's own. It adds about
    # 12KB to every program, as the SDK bundle is linked whole, so it can be
    # turned off. With PICOFUSE_STDIO_USB_RESET, it has the
    # SDK's vendor interface (pico_usb_reset), which picotool's -f uses to reboot
    # into BOOTSEL, or to run what's in flash, without the buttons.
    if(PICOFUSE_STDIO_USB AND NOT PICOFUSE_USB)
        list(APPEND _picosdk_targets tinyusb_device_unmarked pico_unique_id)
        add_compile_definitions(PICOFUSE_STDIO_USB=1
            SYS_STDIO_USB_CONNECT_TIMEOUT_MS=${PICOFUSE_STDIO_USB_CONNECT_TIMEOUT_MS})
        if(PICOFUSE_STDIO_USB_RESET)
            list(APPEND _picosdk_targets pico_usb_reset)
            # Its driver's registered here, as the SDK only does it for pico_stdio_usb
            add_compile_definitions(PICO_ENABLE_USB_RESET_VIA_VENDOR_INTERFACE=1
                PICO_USB_RESET_INCLUDE_DEFAULT_APP_DRIVER_CB=1)
            # BOOTSEL without its drive, only picotool's interface, so a Mac doesn't
            # mount one, and warn it wasn't ejected when picotool runs the program
            if(NOT PICOFUSE_BOOTSEL_DRIVE)
                add_compile_definitions(PICO_USB_RESET_BOOTSEL_INTERFACE_DISABLE_MASK=1)
            endif()
        else()
            add_compile_definitions(PICO_ENABLE_USB_RESET_VIA_VENDOR_INTERFACE=0)
        endif()
    endif()

    # Shared interrupt handlers are four for the SDK, or six with its own
    # pico_stdio_usb, but picofuse's take one each too: its USB stdio, the
    # GPIO callbacks on each core, CYW43's, infrared and SPI DMA
    add_compile_definitions(PICO_MAX_SHARED_IRQ_HANDLERS=8)

    if(PICOFUSE_USB)
        # Every RP2040/RP2350 board has the same on-chip dual-role USB
        # controller (unlike CYW43 above, nothing board-specific to check).
        # hw/pico/usb.c (compiled instead of the stub only when PICOFUSE_USB
        # holds - see its own CMakeLists.txt) needs the TinyUSB host stack;
        # tusb_config.h (include/runtime/pico) configures it for host-only,
        # no interface class drivers - see that file's own doc.
        list(APPEND _picosdk_targets tinyusb_host)
    endif()

    # Generate the combined Pico SDK bundle
    set(_pico_clib_interface_dir ${PICO_SDK_PATH}/src/rp2_common/pico_clib_interface)
    set(_pico_runtime_dir ${PICO_SDK_PATH}/src/rp2_common/pico_runtime)
    set(_pico_sdk_bundle_sources
        ${_pico_runtime_dir}/runtime.c
        ${_pico_clib_interface_dir}/newlib_interface.c
        ${CMAKE_CURRENT_LIST_DIR}/src/runtime/pico/stdout.c # Also stubs newlib's own puts()
        ${CMAKE_CURRENT_LIST_DIR}/src/runtime/pico/mbedtls.c
    )
    set(_pico_sdk_bundle_headers pico_binary_info_headers pico_runtime_headers)
    # lwIP's loopback, which lwIP itself calls, so it's in the bundle with it
    if(PICO_CYW43_SUPPORTED AND PICOFUSE_WIFI)
        list(APPEND _pico_sdk_bundle_sources ${CMAKE_CURRENT_LIST_DIR}/src/runtime/pico/lwip.c)
    endif()
    if(PICOFUSE_STDIO_USB AND NOT PICOFUSE_USB)
        list(APPEND _pico_sdk_bundle_sources
            ${PICO_SDK_PATH}/src/rp2_common/pico_stdio_usb/stdio_usb_descriptors.c)
        list(APPEND _pico_sdk_bundle_headers pico_stdio_usb_headers pico_usb_reset_headers)
    endif()
    # cxa_guard.c was only added in Pico SDK 2.3.0; older SDKs don't need/have it.
    if(EXISTS ${_pico_clib_interface_dir}/cxa_guard.c)
        list(APPEND _pico_sdk_bundle_sources ${_pico_clib_interface_dir}/cxa_guard.c)
    endif()
    picofuse_add_pico_sdk_bundle(picosdk
        TARGETS ${_picosdk_targets}
        SOURCES ${_pico_sdk_bundle_sources}
        HEADER_DEPS ${_pico_sdk_bundle_headers}
    )

    # The SDK's panics, such as its allocator's "Out of memory", go through
    # sys_panicf(), so they're written where picofuse's output goes, with the
    # "[PANIC] " the testrunner looks for, not to the SDK's own stdio, which
    # picofuse doesn't use
    target_compile_definitions(picosdk_static PRIVATE
        PICO_PANIC_FUNCTION=sys_panicf PICO_PANIC_FUNCTION_DOES_NOT_RETURN=1)

    # Add the combined pico SDK libraries target
    picofuse_add_pico_sdk_libs_target(pico_sdk_libs)
    target_include_directories(picosdk_static PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}/include
        # mbedtls_config.h and lwipopts.h are both found via a bare
        # #include from vendored SDK headers, so include/runtime/pico
        # (where every Pico-only runtime config header lives) must be on
        # the search path.
        ${CMAKE_CURRENT_LIST_DIR}/include/runtime/pico
    )

    if(PICO_CYW43_SUPPORTED)
        # printf support for cyw43: force-include a header that redirects
        # CYW43_PRINTF to sys_debugf()
        target_compile_options(picosdk_static PRIVATE
            "$<$<COMPILE_LANGUAGE:C>:SHELL:-include ${CMAKE_CURRENT_LIST_DIR}/include/runtime/pico/cyw43_debug.h>"
        )
    endif()
endif()

# Lowercase and uppercase system name
# SYSTEM_NAME_PICO // SYSTEM_NAME=pico
# SYSTEM_NAME_DARWIN // SYSTEM_NAME=darwin
# SYSTEM_NAME_LINUX // SYSTEM_NAME=linux
string(TOLOWER ${CMAKE_SYSTEM_NAME} SYSTEM_NAME_LOWER)
string(TOUPPER ${CMAKE_SYSTEM_NAME} SYSTEM_NAME_UPPER)
string(TOLOWER ${CMAKE_SYSTEM_PROCESSOR} PROCESSOR_NAME_LOWER)

# What's being built for, which is where libraries are installed: the board
# (e.g. pico2_w), or else the host (e.g. darwin-arm64, linux-x86_64)
if(DEFINED PICO_BOARD)
    set(PICOFUSE_TARGET ${PICO_BOARD})
else()
    set(PICOFUSE_TARGET ${SYSTEM_NAME_LOWER}-${PROCESSOR_NAME_LOWER})
endif()

# Set include directories for project headers
include(${CMAKE_CURRENT_LIST_DIR}/cmake/picosdk_executable.cmake)

# Compile options: a release is built for speed on a host, and for size on a board,
# whose flash and RAM are small
set(_picofuse_release_opt -O3)
if(DEFINED PICO_BOARD)
    set(_picofuse_release_opt -Os)
endif()
add_compile_options(
    "-Wall"
    "-Wextra"
    "$<$<CONFIG:Release>:${_picofuse_release_opt}>"
    "$<$<CONFIG:Release>:-DNDEBUG>"
    "-DSYSTEM_NAME_${SYSTEM_NAME_UPPER}"
    "-DSYSTEM_NAME=\"${SYSTEM_NAME_LOWER}\""
    "-DSYSTEM_PROCESSOR=\"${PROCESSOR_NAME_LOWER}\""
    "-DPICOFUSE_VERSION=\"${PROGRAM_VERSION}\""
)

# Libraries
add_subdirectory(src/picofuse)

# Examples
add_subdirectory(examples/blink)
add_subdirectory(examples/flags)
add_subdirectory(examples/stdin)
add_subdirectory(examples/pitft)
add_subdirectory(examples/tone)
add_subdirectory(examples/chord)
add_subdirectory(examples/sampler)
add_subdirectory(examples/waves)
add_subdirectory(examples/siren)
add_subdirectory(examples/mp3)
add_subdirectory(examples/player)
if(NOT DEFINED PICO_BOARD)
    # A --server command-line argument doesn't fit Pico (no argv, no
    # interactive terminal) - host-only, like test/CMakeLists.txt's own
    # hw_020.
    add_subdirectory(examples/echo/client)
endif()

# Hardware test runner
add_subdirectory(src/testrunner)

# Tests
include(CTest)
add_subdirectory("test")

# Install
include(${CMAKE_CURRENT_LIST_DIR}/cmake/picosdk_install.cmake)
picofuse_install()
if(NOT DEFINED PICO_BOARD)
    include(${CMAKE_CURRENT_LIST_DIR}/cmake/picotool.cmake)
    picofuse_install_picotool()
endif()
