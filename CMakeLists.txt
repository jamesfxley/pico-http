cmake_minimum_required(VERSION 3.26)

include(cmake/pico_family_bootstrap.cmake)

# Firmware needs CYW43 for its radio, and the device suite and footprint
# budget cover only the RP2350 (FW-1); only the consumer-selected board is
# checked (AR-12).
pico_family_bootstrap(PICO_HTTP PLATFORM rp2350 CYW43)

project(pico_http VERSION 0.1.0 LANGUAGES C CXX ASM)

house_cxx_common_settings(${PICO_HTTP_BUILD_FIRMWARE})
pico_family_init_sdk(${PICO_HTTP_BUILD_FIRMWARE})

# The SDK adds vendor sources to firmware targets, so owned sources take
# -Werror per source. Host targets take it directly. Freestanding hardening
# follows the toolchain.
house_cxx_add_strict_target(pico_http_strict
    VENDOR_SOURCES ${PICO_HTTP_BUILD_FIRMWARE}
)

# Profile definitions propagate through pico_http_config because they
# determine consumer class layouts.
pico_family_declare_profile(PICO_HTTP NAME PROFILE
    DEFAULT default VALUES default p8-rp2350
    DOC "pico-http sizing profile: default or p8-rp2350")

# Sanitizers are set before creating GoogleTest so both sides of library
# boundaries are instrumented.
house_cxx_enable_sanitizers(PICO_HTTP)

# Options are declared before subdirectories read them.
house_cxx_declare_tests_option(PICO_HTTP)

# Fuzzing is declared here so unsupported configurations report why it is
# unavailable.
house_cxx_declare_fuzzers_option(PICO_HTTP)

# Example firmware images (benchmark app, etc.) are firmware-only.
set(PICO_HTTP_ENABLE_EXAMPLES_DEFAULT OFF)
if(PROJECT_IS_TOP_LEVEL AND PICO_HTTP_BUILD_FIRMWARE)
    set(PICO_HTTP_ENABLE_EXAMPLES_DEFAULT ON)
endif()
option(PICO_HTTP_ENABLE_EXAMPLES "Build the firmware examples"
    ${PICO_HTTP_ENABLE_EXAMPLES_DEFAULT})

# The top-level project owns package exports for host and firmware.
house_cxx_declare_install_option(PICO_HTTP)

# Exported targets need their dependencies in an export set, so dependency
# install rules are enabled before fetching.
pico_family_propagate_install(PICO_HTTP PICO_UTIL)
pico_family_dependency(pico_util
    REPOSITORY https://github.com/jamesfxley/pico-util.git
    REVISION 870e68b33012c9052d3336be4ad9abd58d44d4d1)
pico_family_make_available(pico_util)

# Only the firmware examples log; the library and its package do not depend
# on pico-logging.
if(PICO_HTTP_ENABLE_EXAMPLES AND PICO_HTTP_BUILD_FIRMWARE)
    pico_family_dependency(pico_logging
        REPOSITORY https://github.com/jamesfxley/pico-logging.git
        REVISION 724f4555863d60fb68b1ddff944c0ce89398c16a)
    pico_family_make_available(pico_logging)
endif()

set(PICO_LWIPOPTS_TARGET "" CACHE STRING "Target carrying the application's lwipopts.h")

# lwIP for pico_http::lwip_raw in a build without the Pico SDK. The names of
# the targets that together supply lwIP's core sources, the port's arch/
# headers and, unless PICO_LWIPOPTS_TARGET names it, lwipopts.h. Firmware
# builds always use the Pico SDK's lwIP, so naming targets there is an error.
set(PICO_HTTP_LWIP_TARGET "" CACHE STRING
    "Target(s) supplying lwIP for pico_http::lwip_raw in a build without the Pico SDK")
# The host tests build lwIP from this source tree.
set(PICO_HTTP_HOST_LWIP_DIR "/opt/pico-sdk/lib/lwip" CACHE PATH
    "lwIP source tree the host tests of pico_http::lwip_raw build")

if(PICO_HTTP_BUILD_FIRMWARE AND PICO_HTTP_LWIP_TARGET)
    message(FATAL_ERROR
        "pico_http: PICO_HTTP_LWIP_TARGET is '${PICO_HTTP_LWIP_TARGET}', but "
        "a firmware build always uses the Pico SDK's lwIP. Unset it, or "
        "configure a build without the Pico SDK.")
endif()

# A name that is not a target would link as a plain library and fail late.
# The caller may define its lwIP targets after this project is added, so the
# check runs at the end of the top-level directory, when they exist.
function(pico_http_check_lwip_targets)
    foreach(pico_http_lwip_target IN LISTS ARGN)
        if(NOT TARGET ${pico_http_lwip_target})
            message(FATAL_ERROR
                "pico_http: PICO_HTTP_LWIP_TARGET names "
                "'${pico_http_lwip_target}', which is not a target. Create "
                "it before the end of the top-level CMakeLists.txt.")
        endif()
    endforeach()
endfunction()
if(PICO_HTTP_LWIP_TARGET AND NOT PICO_HTTP_BUILD_FIRMWARE)
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}"
        CALL pico_http_check_lwip_targets ${PICO_HTTP_LWIP_TARGET})
endif()

# The host tests of lwip_raw build lwIP from PICO_HTTP_HOST_LWIP_DIR. A build
# that names its own lwIP target runs no lwip_raw tests: they need the lwIP
# configuration of the test tree.
set(PICO_HTTP_HOST_LWIP_TEST OFF)
if(PICO_HTTP_ENABLE_TESTS AND NOT PICO_HTTP_BUILD_FIRMWARE
   AND PICO_HTTP_LWIP_TARGET)
    message(STATUS
        "pico_http: the lwip_raw host tests are skipped because "
        "PICO_HTTP_LWIP_TARGET names this build's lwIP; they need the lwIP "
        "configuration of tests/lwip_raw.")
elseif(PICO_HTTP_ENABLE_TESTS AND NOT PICO_HTTP_BUILD_FIRMWARE)
    foreach(pico_http_lwip_file IN ITEMS
            src/core/tcp.c contrib/ports/unix/port/include/arch/cc.h)
        if(NOT EXISTS "${PICO_HTTP_HOST_LWIP_DIR}/${pico_http_lwip_file}")
            message(FATAL_ERROR
                "pico_http: the host tests of lwip_raw need lwIP, but "
                "${PICO_HTTP_HOST_LWIP_DIR}/${pico_http_lwip_file} does not "
                "exist. Set PICO_HTTP_HOST_LWIP_DIR to an lwIP source tree "
                "or turn the tests off.")
        endif()
    endforeach()
    set(PICO_HTTP_HOST_LWIP_TEST ON)
endif()

# lwip_raw is built when lwIP is available to it: firmware (SDK lwIP), a
# consumer-named target, or the host test build.
set(PICO_HTTP_BUILD_LWIP_RAW OFF)
if(PICO_HTTP_BUILD_FIRMWARE OR PICO_HTTP_LWIP_TARGET
   OR PICO_HTTP_HOST_LWIP_TEST)
    set(PICO_HTTP_BUILD_LWIP_RAW ON)
endif()
# posix is built for Linux hosts. It uses accept4(), pipe2() and the SOCK_*
# creation flags, which Linux provides; firmware and other hosts configure
# without it.
set(PICO_HTTP_BUILD_POSIX OFF)
if(NOT PICO_HTTP_BUILD_FIRMWARE AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(PICO_HTTP_BUILD_POSIX ON)
endif()
set(PICO_HTTP_WIFI_SSID "" CACHE STRING "Wi-Fi SSID the example firmware should join")
set(PICO_HTTP_WIFI_PASSWORD "" CACHE STRING "Wi-Fi password (WPA2-PSK)")

# The device-test application offers an explicitly selected whole-build lwIP
# configuration (AR-10).
if(PROJECT_IS_TOP_LEVEL AND PICO_HTTP_BUILD_FIRMWARE)
    include(tests/device/lwipopts.cmake)
endif()

add_subdirectory(src)

if(PROJECT_IS_TOP_LEVEL AND PICO_HTTP_BUILD_FIRMWARE)
    add_subdirectory(tests/device)
endif()

if(PICO_HTTP_ENABLE_TESTS)
    house_cxx_enable_gtest()
    add_subdirectory(tests)
endif()

# Host builds ignore PICO_HTTP_ENABLE_EXAMPLES because the images need the
# SDK.
if(PICO_HTTP_ENABLE_EXAMPLES AND PICO_HTTP_BUILD_FIRMWARE)
    add_subdirectory(examples)
endif()

if(PICO_HTTP_ENABLE_INSTALL)
    # house_cxx_install_package strips the namespace prefix so imported
    # targets match source targets. Host test support is exported for
    # downstream tests.
    set(PICO_HTTP_EXPORT_TARGETS
        pico_http_strict
        pico_http_core
        pico_http_lwipopts_assertions
        pico_http_lwipopts_fallback
        pico_http_config
        pico_http_util
        pico_http_tcp
        pico_http_http
    )

    # Internal export needed for the static library link closure. Its device
    # include paths and options are build-only, not an installed module API.
    if(TARGET pico_http_device_lwipopts)
        list(APPEND PICO_HTTP_EXPORT_TARGETS pico_http_device_lwipopts)
    endif()

    # Only targets built in this configuration are exported. Firmware exports
    # lwip_raw against the SDK's lwIP. A build without the SDK exports it as
    # the separate lwip_raw component, below.
    if(PICO_HTTP_BUILD_FIRMWARE)
        list(APPEND PICO_HTTP_EXPORT_TARGETS
            pico_http_lwip_raw
            pico_http_lwip_pico_cyw43)
    else()
        list(APPEND PICO_HTTP_EXPORT_TARGETS pico_http_testing)
    endif()

    # It has no dependency outside the package, so it belongs to the main
    # export set rather than a component.
    if(PICO_HTTP_BUILD_POSIX)
        list(APPEND PICO_HTTP_EXPORT_TARGETS pico_http_posix)
    endif()

    # The helper below installs one export set under this package name, and
    # the lwip_raw component export is installed beside it.
    set(PICO_HTTP_PACKAGE pico_http)
    pico_family_sdk_config_snippet(PICO_HTTP_SDK_CONFIG TARGETS ${PICO_HTTP_EXPORT_TARGETS})
    if(PICO_HTTP_BUILD_FIRMWARE)
        # The target is exported above against the SDK's lwIP, so the package
        # answers the component without a consumer-supplied lwIP.
        file(APPEND "${PICO_HTTP_SDK_CONFIG}" [=[

# Component lwip_raw: exported above against the SDK's lwIP.
set(pico_http_lwip_raw_FOUND TRUE)
]=])
    else()
        include(GNUInstallDirs)
        if(PICO_HTTP_LWIP_TARGET)
            # house_cxx_install_package installs a single export set and has
            # no component support, so this export is written here, to the
            # directory the helper installs the package's other files to. The
            # host build of lwip_raw links the lwIP of this build, which a
            # package cannot carry, so the component has its own export file
            # that a consumer includes only when it requests lwip_raw and
            # supplies lwIP.
            set_target_properties(pico_http_lwip_raw PROPERTIES
                EXPORT_NAME lwip_raw)
            export(TARGETS pico_http_lwip_raw
                NAMESPACE pico_http::
                FILE ${CMAKE_CURRENT_BINARY_DIR}/pico_http_lwip_rawTargets.cmake)
            install(TARGETS pico_http_lwip_raw
                EXPORT pico_http_lwip_rawTargets
                FILE_SET HEADERS DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
            install(EXPORT pico_http_lwip_rawTargets
                NAMESPACE pico_http::
                DESTINATION
                    ${CMAKE_INSTALL_LIBDIR}/cmake/${PICO_HTTP_PACKAGE})
            file(APPEND "${PICO_HTTP_SDK_CONFIG}" [=[

# Component lwip_raw: the consumer supplies lwIP.
list(FIND pico_http_FIND_COMPONENTS lwip_raw pico_http_lwip_raw_index)
if(NOT pico_http_lwip_raw_index EQUAL -1)
    set(pico_http_lwip_raw_reason "")
    if(NOT PICO_HTTP_LWIP_TARGET)
        string(CONCAT pico_http_lwip_raw_reason
            "the lwip_raw component takes lwIP from the consumer: set "
            "PICO_HTTP_LWIP_TARGET to the target(s) supplying lwIP's core "
            "sources, the port's arch/ headers and lwipopts.h before "
            "find_package(pico_http).")
    endif()
    foreach(pico_http_lwip_target IN LISTS PICO_HTTP_LWIP_TARGET)
        if(NOT TARGET ${pico_http_lwip_target})
            set(pico_http_lwip_raw_reason
                "PICO_HTTP_LWIP_TARGET names '${pico_http_lwip_target}', which is not a target.")
        endif()
    endforeach()
    if(pico_http_lwip_raw_reason)
        set(pico_http_lwip_raw_FOUND FALSE)
        if(pico_http_FIND_REQUIRED_lwip_raw)
            string(CONCAT pico_http_NOT_FOUND_MESSAGE
                "component lwip_raw: ${pico_http_lwip_raw_reason}")
        endif()
    else()
        include("${CMAKE_CURRENT_LIST_DIR}/pico_http_lwip_rawTargets.cmake")
        set_property(TARGET pico_http::lwip_raw APPEND PROPERTY
            INTERFACE_LINK_LIBRARIES ${PICO_HTTP_LWIP_TARGET})
        set(pico_http_lwip_raw_FOUND TRUE)
    endif()
    unset(pico_http_lwip_raw_reason)
    unset(pico_http_lwip_target)
endif()
unset(pico_http_lwip_raw_index)
]=])
        else()
            file(APPEND "${PICO_HTTP_SDK_CONFIG}" [=[

# Component lwip_raw: this package was built without it.
list(FIND pico_http_FIND_COMPONENTS lwip_raw pico_http_lwip_raw_index)
if(NOT pico_http_lwip_raw_index EQUAL -1)
    set(pico_http_lwip_raw_FOUND FALSE)
    if(pico_http_FIND_REQUIRED_lwip_raw)
        string(CONCAT pico_http_NOT_FOUND_MESSAGE
            "component lwip_raw: this pico_http package was built without "
            "lwip_raw. Build it with PICO_HTTP_LWIP_TARGET naming the "
            "target(s) supplying lwIP.")
    endif()
endif()
unset(pico_http_lwip_raw_index)
]=])
        endif()
    endif()

    house_cxx_install_package(
        PACKAGE ${PICO_HTTP_PACKAGE} VERSION ${PROJECT_VERSION}
        CONFIG_SNIPPET "${PICO_HTTP_SDK_CONFIG}"
        NAMESPACE pico_http
        TARGETS ${PICO_HTTP_EXPORT_TARGETS}
        DEPENDS pico_util
    )
endif()
