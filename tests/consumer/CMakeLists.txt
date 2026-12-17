cmake_minimum_required(VERSION 3.26)
if(PICO_SDK_PATH)
    include(${PICO_SDK_PATH}/external/pico_sdk_import.cmake)
    project(pico_http_consumer_smoke LANGUAGES C CXX ASM)
    pico_sdk_init()
    set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)
else()
    project(pico_http_consumer_smoke LANGUAGES CXX)
endif()

# The installed package finds emb-http, which supplies the profile
# definitions. The smoke test must be excluded by .lintignore because it has
# no entry in the merged compile database.
find_package(pico_http REQUIRED)

if(PICO_SDK_PATH)
    add_executable(consumer_smoke firmware_smoke.cxx)
else()
    add_executable(consumer_smoke consumer_smoke.cxx)
endif()

# Naming each exported target detects a missing export. The emb_http targets
# come from the package pico_http finds, so naming them detects a missing
# dependency, including the shipped test double.
target_link_libraries(consumer_smoke PRIVATE
    emb_http::core
    emb_http::config
    emb_http::tcp
    emb_http::http
    pico_http::lwipopts_assertions
    pico_http::lwipopts_fallback
)

target_compile_features(consumer_smoke PRIVATE cxx_std_20)

if(PICO_SDK_PATH)
    target_include_directories(consumer_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(consumer_smoke PRIVATE
        pico_http::lwip_raw
        pico_http::lwip_pico_cyw43)
else()
    target_link_libraries(consumer_smoke PRIVATE emb_http::testing)
    # A Linux host package must offer the POSIX transport; naming it here
    # fails the configure if the export is missing.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_libraries(consumer_smoke PRIVATE pico_http::posix)
        target_compile_definitions(consumer_smoke PRIVATE CONSUMER_POSIX)
    endif()
endif()
