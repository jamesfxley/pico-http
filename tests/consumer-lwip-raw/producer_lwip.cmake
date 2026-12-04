# Included by the producer's project() through CMAKE_PROJECT_pico_http_INCLUDE
# in the consumer gate. The producer builds without its tests, so it has no
# host lwIP target of its own; this creates the one its PICO_HTTP_LWIP_TARGET
# names, from the same files as the host tests and the consumer. The root
# CMakeLists.txt declares PICO_HTTP_HOST_LWIP_DIR only after project(), and
# checks the target at the end of the directory, so the target is created
# between the two.
include(${CMAKE_CURRENT_LIST_DIR}/../lwip_raw/host_lwip.cmake)

function(pico_http_add_producer_lwip)
    pico_http_add_host_lwip(pico_http_producer_lwip "${PICO_HTTP_HOST_LWIP_DIR}")
endfunction()

cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}"
    CALL pico_http_add_producer_lwip)
