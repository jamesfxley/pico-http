# The host tests of pico_http::lwip_raw run over the lwIP that host_lwip.cmake
# builds from the tree in PICO_HTTP_HOST_LWIP_DIR.
include(${CMAKE_CURRENT_LIST_DIR}/host_lwip.cmake)
pico_http_add_host_lwip(pico_http_host_lwip "${PICO_HTTP_HOST_LWIP_DIR}")

house_cxx_add_module_test(pico_http lwip_raw
    SOURCES
        lwip_raw_transport_test.cpp
    LIBRARIES pico_http::lwip_raw
)
