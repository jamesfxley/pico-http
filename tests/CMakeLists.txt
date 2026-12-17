# The generic lwIP transport runs over a loopback lwIP built for the tests.
if(PICO_HTTP_HOST_LWIP_TEST)
    add_subdirectory(lwip_raw)
endif()
# The reference lwIP configuration is checked against the active profile.
add_subdirectory(lwipopts)
# The POSIX transport runs over loopback sockets and needs no lwIP.
if(PICO_HTTP_BUILD_POSIX)
    add_subdirectory(posix)
endif()
# The document examples are compiled without linking. Each of the three
# harnesses includes emb-http's headers and the header of the pico-http
# adapter its document shows: the firmware factory or the POSIX transport.
if(NOT PICO_HTTP_BUILD_FIRMWARE)
    add_subdirectory(docs)
endif()
