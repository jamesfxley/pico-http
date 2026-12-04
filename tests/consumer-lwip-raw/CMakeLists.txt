cmake_minimum_required(VERSION 3.26)
project(pico_http_consumer_lwip_raw LANGUAGES C CXX)

# A consumer that brings its own lwIP, built from the lwIP tree in
# CONSUMER_LWIP_DIR with the configuration of the host tests. The case passes
# PICO_HTTP_LWIP_TARGET, naming it, to request the lwip_raw component with it,
# and leaves it unset to check the refusal. The source must be excluded by
# .lintignore because it has no entry in the merged compile database.
if(NOT CONSUMER_LWIP_DIR)
    message(FATAL_ERROR "CONSUMER_LWIP_DIR must name an lwIP source tree.")
endif()
include(${CMAKE_CURRENT_SOURCE_DIR}/../lwip_raw/host_lwip.cmake)
pico_http_add_host_lwip(consumer_lwip "${CONSUMER_LWIP_DIR}")

find_package(pico_http CONFIG REQUIRED COMPONENTS lwip_raw)

add_executable(consumer_smoke consumer_smoke.cxx)
target_compile_features(consumer_smoke PRIVATE cxx_std_20)
target_link_libraries(consumer_smoke PRIVATE pico_http::lwip_raw)
