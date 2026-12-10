# The host tests of pico_http::lwip_raw run over the lwIP that host_lwip.cmake
# builds from the tree in PICO_HTTP_HOST_LWIP_DIR.
include(${CMAKE_CURRENT_LIST_DIR}/host_lwip.cmake)
pico_http_add_host_lwip(pico_http_host_lwip "${PICO_HTTP_HOST_LWIP_DIR}")

house_cxx_add_module_test(pico_http lwip_raw
    SOURCES
        lwip_raw_transport_test.cpp
    LIBRARIES pico_http::lwip_raw
)

# The same tests over a second lwIP whose segments carry the timestamp option
# and the output hooks' option bytes (lwipopts/lwipopts.h), so the transport's
# send sizing meets option lengths the first build lacks (AR-5). The transport
# is compiled again against that lwIP: pico_http::lwip_raw carries the first
# build, and linking both would define every lwIP symbol twice. The library and
# the test mirror pico_http_lwip_raw's host branch in src/tcp/lwip_raw and
# house_cxx_add_module_test.
#
# Only the unsanitized tree builds it. lwIP 2.2.1's tcp_parseopt shifts a
# received timestamp byte into the sign bit of an int (tcp_in.c:1999), which
# the undefined-behaviour sanitizer of the sanitize and fuzz trees stops on.
if(PICO_HTTP_SANITIZE OR PICO_HTTP_ENABLE_FUZZERS)
    return()
endif()

pico_http_add_host_lwip(pico_http_host_lwip_tcp_options
    "${PICO_HTTP_HOST_LWIP_DIR}"
    DEFINITIONS PICO_HTTP_HOST_LWIP_TCP_OPTIONS)
# The output hooks are owned code: built with the strict flags, and their
# header reached as a normal include so its includers are warned on it.
add_library(pico_http_tcp_option_hooks STATIC hooks/tcp_option_hooks.cpp)
house_cxx_werror_sources(hooks/tcp_option_hooks.cpp)
target_include_directories(pico_http_tcp_option_hooks PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/hooks")
target_compile_features(pico_http_tcp_option_hooks PRIVATE cxx_std_20)
target_link_libraries(pico_http_tcp_option_hooks PRIVATE pico_http_strict)
target_link_libraries(pico_http_host_lwip_tcp_options PUBLIC
    pico_http_tcp_option_hooks)

set(pico_http_lwip_raw_dir "${pico_http_SOURCE_DIR}/src/tcp/lwip_raw")
add_library(pico_http_lwip_raw_tcp_options STATIC
    "${pico_http_lwip_raw_dir}/lwip_raw_transport.cpp")
house_cxx_werror_sources("${pico_http_lwip_raw_dir}/lwip_raw_transport.cpp")
target_include_directories(pico_http_lwip_raw_tcp_options PUBLIC
    "${pico_http_lwip_raw_dir}/include")
target_compile_features(pico_http_lwip_raw_tcp_options PUBLIC cxx_std_20)
target_link_libraries(pico_http_lwip_raw_tcp_options
    PUBLIC
        pico_http::tcp
        pico_http::lwipopts_assertions
        pico_http_host_lwip_tcp_options
    PRIVATE
        pico_http_strict
)

add_executable(pico_http_lwip_raw_tcp_options_tests
    lwip_raw_transport_test.cpp)
target_compile_features(pico_http_lwip_raw_tcp_options_tests PRIVATE
    cxx_std_20)
target_link_libraries(pico_http_lwip_raw_tcp_options_tests PRIVATE
    pico_http_strict
    pico_http_lwip_raw_tcp_options
    GTest::gtest_main
)
gtest_discover_tests(pico_http_lwip_raw_tcp_options_tests
    TEST_PREFIX "pico_http.tcp_options.")
