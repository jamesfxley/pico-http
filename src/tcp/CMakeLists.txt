# The host-safe transport core is header-only. The generic lwIP transport is
# built wherever lwIP is available to it; its Pico glue is firmware-only. The
# POSIX transport is built for Linux hosts.
add_library(pico_http_tcp INTERFACE)
add_library(pico_http::tcp ALIAS pico_http_tcp)

target_sources(pico_http_tcp INTERFACE
    FILE_SET HEADERS
    BASE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/include
    FILES
        include/pico_http/tcp/tcp_transport.hpp
        include/pico_http/tcp/connection_id.hpp
        # TransportBase is installed for downstream transport implementations.
        include/pico_http/tcp/transport_base.hpp
        include/pico_http/tcp/detail/slot_table.hpp
        include/pico_http/tcp/detail/timeout_scheduler.hpp
)

target_include_directories(pico_http_tcp INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_compile_features(pico_http_tcp INTERFACE cxx_std_20)

target_link_libraries(pico_http_tcp INTERFACE
    pico_http::config
    pico_http::util
)

if(PICO_HTTP_BUILD_LWIP_RAW)
    add_subdirectory(lwip_raw)
endif()
# The POSIX transport needs Linux sockets and nothing else. A firmware build
# never builds it, and a host that is not Linux, such as Windows, configures
# without it.
if(PICO_HTTP_BUILD_POSIX)
    add_subdirectory(posix)
endif()
if(PICO_HTTP_BUILD_FIRMWARE)
    add_subdirectory(lwip_pico_cyw43)
endif()

# Host tests cover the portable core and, over a loopback lwIP, the generic
# lwIP transport; device tests cover the lwIP transport on the Pico and its
# Pico glue.
