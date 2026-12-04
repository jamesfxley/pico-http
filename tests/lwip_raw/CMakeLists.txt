# lwIP for the host tests of pico_http::lwip_raw: its core and IPv4 sources
# from the lwIP tree in PICO_HTTP_HOST_LWIP_DIR, the unix port's arch/ headers
# and this directory's lwipopts.h. The port's sys_arch.c is not built: with
# NO_SYS it adds only a wall clock and a random source, which the test
# supplies so that time is deterministic.
set(LWIP_DIR "${PICO_HTTP_HOST_LWIP_DIR}")

# lwIP's own file lists (src/Filelists.cmake) also configure its
# documentation into the source tree, so the lists are repeated here: the core
# and IPv4 sources. The configuration selects what each file compiles.
set(PICO_HTTP_HOST_LWIP_CORE
    init def dns inet_chksum ip mem memp netif pbuf raw stats sys altcp
    altcp_alloc altcp_tcp tcp tcp_in tcp_out timeouts udp)
set(PICO_HTTP_HOST_LWIP_CORE4
    acd autoip dhcp etharp icmp igmp ip4_frag ip4 ip4_addr)
set(PICO_HTTP_HOST_LWIP_SOURCES "")
foreach(name IN LISTS PICO_HTTP_HOST_LWIP_CORE)
    list(APPEND PICO_HTTP_HOST_LWIP_SOURCES "${LWIP_DIR}/src/core/${name}.c")
endforeach()
foreach(name IN LISTS PICO_HTTP_HOST_LWIP_CORE4)
    list(APPEND PICO_HTTP_HOST_LWIP_SOURCES
        "${LWIP_DIR}/src/core/ipv4/${name}.c")
endforeach()

add_library(pico_http_host_lwip STATIC ${PICO_HTTP_HOST_LWIP_SOURCES})

# lwIP is third-party C: it takes no pico_http_strict flags. Its headers are
# SYSTEM so that the strict flags of the sources including them do not apply.
target_include_directories(pico_http_host_lwip SYSTEM PUBLIC
    "${LWIP_DIR}/src/include"
    "${LWIP_DIR}/contrib/ports/unix/port/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/lwipopts"
)

# The profile definitions select the window and pool sizes.
target_link_libraries(pico_http_host_lwip PUBLIC pico_http::config)

house_cxx_add_module_test(pico_http lwip_raw
    SOURCES
        lwip_raw_transport_test.cpp
    LIBRARIES pico_http::lwip_raw
)
