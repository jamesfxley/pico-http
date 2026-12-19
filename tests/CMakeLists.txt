# The generic lwIP transport runs over a loopback lwIP built for the tests.
if(PICO_HTTP_HOST_LWIP_TEST)
    add_subdirectory(lwip_raw)
endif()
# The reference lwIP configuration is checked against the active profile.
add_subdirectory(lwipopts)
# The document examples are compiled without linking. Each harness includes
# emb-http's headers and the firmware factory's header.
if(NOT PICO_HTTP_BUILD_FIRMWARE)
    add_subdirectory(docs)
endif()
