picofuse_library(
    NAME picofuse-net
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
        ../posix/servers.c
        ../mqtt/mqtt.c
        ../mqtt/connect.c
        ../mqtt/publish.c
        ../mqtt/io.c
        ../mqtt/poll.c
        ../mqtt/subscribe.c
        ../poll.c
        ../posix/socket.c
        ../posix/listener.c
)

target_include_directories(picofuse-net PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(picofuse-net PRIVATE picofuse-sys picofuse-hid)
