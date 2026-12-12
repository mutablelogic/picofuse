# libusb-1.0 has no CMake config package - discovered via pkg-config, same
# as picofuse-sys's own hw/linux/CMakeLists.txt did.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_search_module(LIBUSB QUIET libusb-1.0)
endif()

# Wi-Fi through NetworkManager, over D-Bus with sd-bus, from libsystemd
set(_wifi_src ../stub/wifi.c)
if(PICOFUSE_WIFI AND PkgConfig_FOUND)
    pkg_check_modules(LIBSYSTEMD QUIET IMPORTED_TARGET libsystemd)
    if(LIBSYSTEMD_FOUND)
        message(STATUS "Found libsystemd: enabling the NetworkManager Wi-Fi backend")
        set(_wifi_src wifi_nm.c ../posix/address.c)
    else()
        message(WARNING "libsystemd not found, so there's no Wi-Fi: install it, such as libsystemd-dev (Debian, Ubuntu), or configure with -D PICOFUSE_WIFI=OFF")
    endif()
endif()

set(_usb_src ../stub/usb.c)
if(PICOFUSE_USB AND LIBUSB_FOUND)
    message(STATUS "Found libusb-1.0: enabling Linux USB backend")
    set(_usb_src ../libusb/usb.c)
elseif(PICOFUSE_USB)
    message(WARNING "libusb-1.0 not found, so there's no USB: install it, such as libusb (Homebrew) or libusb-1.0-0-dev (Debian, Ubuntu), or configure with -D PICOFUSE_USB=OFF")
endif()

picofuse_library(
    NAME picofuse-hw
    SOURCES
        gpio.c
        i2c.c
        init.c
        ../memory/memory.c
        pwm.c
        spi.c
        ../deviceio/deviceio.c
        ../block/block.c
        ../block/arena.c
        ../posix/block.c
        ../sdcard/sdcard.c
        infrared.c
        ../stub/i2s.c
        ../gpio/gpio.c
        ../led/led.c
        ../usb/usb.c
        ../led/blink.c
        ../buzzer/buzzer.c
        ../led/gpio.c
        ../led/pwm.c
        ../led/rgb.c
        ../led/wifi.c
        ../led/default.c
        ../led/neopixel.c
        led_device.c
        adc.c
        ../stub/flash.c
        ../posix/uart.c
        watchdog.c
        ${_wifi_src}
        ${_usb_src}
)

target_include_directories(picofuse-hw PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(picofuse-hw PRIVATE picofuse-sys)
if(LIBSYSTEMD_FOUND AND PICOFUSE_WIFI)
    find_package(Threads REQUIRED)
    target_link_libraries(picofuse-hw PUBLIC PkgConfig::LIBSYSTEMD Threads::Threads)
endif()

if(PICOFUSE_USB AND LIBUSB_FOUND)
    find_package(Threads QUIET)

    target_include_directories(picofuse-hw PRIVATE ${LIBUSB_INCLUDE_DIRS})
    target_compile_options(picofuse-hw PRIVATE ${LIBUSB_CFLAGS_OTHER})
    target_link_directories(picofuse-hw PUBLIC ${LIBUSB_LIBRARY_DIRS})
    target_link_libraries(picofuse-hw PUBLIC ${LIBUSB_LIBRARIES})
    target_link_options(picofuse-hw PUBLIC ${LIBUSB_LDFLAGS_OTHER})

    if(Threads_FOUND)
        target_link_libraries(picofuse-hw PUBLIC Threads::Threads)
    endif()
endif()
