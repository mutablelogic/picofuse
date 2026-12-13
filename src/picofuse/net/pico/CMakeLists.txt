
if(PICOFUSE_WIFI AND PICO_CYW43_SUPPORTED)
    set(_net_src socket.c listener.c servers.c)
else()
    set(_net_src ../stub/socket.c ../stub/servers.c ../stub/hid.c)
endif()

picofuse_library(
    NAME picofuse-net
    LIBRARIES picosdk
    SOURCES
        ../addr/addr.c
        ../url/url.c
        ../http/http.c
        ../lock.c
        ../hid.c
        ../ntp/ntp.c
        ../ntp/hid.c
        ../dns/wire.c
        ../dns/dns.c
        ../dns/hid.c
        ../mqtt/mqtt.c
        ../mqtt/connect.c
        ../mqtt/publish.c
        ../mqtt/io.c
        ../mqtt/poll.c
        ../mqtt/subscribe.c
        ../poll.c
        ${_net_src}
)

target_include_directories(picofuse-net PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(picofuse-net PRIVATE picofuse-sys picofuse-hid)

if(PICOFUSE_WIFI AND PICO_CYW43_SUPPORTED)
    # socket.c/listener.c pull in pico/cyw43_arch.h (transitively
    # lwip/opt.h), which needs lwipopts.h findable on the include path -
    # matches hw/pico/CMakeLists.txt's own identical requirement.
    target_include_directories(picofuse-net PRIVATE
        ${CMAKE_SOURCE_DIR}/include/runtime/pico
    )
endif()
