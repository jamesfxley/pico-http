# The generic lwIP transport is built wherever lwIP is available to it; its
# Pico glue is firmware-only. Each links emb-http's transport interface.
if(PICO_HTTP_BUILD_LWIP_RAW)
    add_subdirectory(lwip_raw)
endif()
if(PICO_HTTP_BUILD_FIRMWARE)
    add_subdirectory(lwip_pico_cyw43)
endif()

# Host tests cover the generic lwIP transport over a loopback lwIP; device tests
# cover the lwIP transport on the Pico and its Pico glue.
