# The generic lwIP transport is built wherever lwIP is available to it; its
# Pico glue is firmware-only. The POSIX transport is built for Linux hosts.
# Each links emb-http's transport interface.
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

# Host tests cover the generic lwIP transport over a loopback lwIP and the
# POSIX transport over loopback sockets; device tests cover the lwIP transport
# on the Pico and its Pico glue.
