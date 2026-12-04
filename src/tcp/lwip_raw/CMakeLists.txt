# Generic raw-API lwIP transport. Platform services arrive through
# ILwipPlatform; no SDK or cyw43 header is included here, so it builds with the
# Pico SDK's lwIP or with any lwIP the consumer supplies.
add_library(pico_http_lwip_raw STATIC
    lwip_raw_transport.cpp
)
add_library(pico_http::lwip_raw ALIAS pico_http_lwip_raw)

# Apply -Werror per owned source so lwIP sources keep their diagnostics.
house_cxx_werror_sources(lwip_raw_transport.cpp)

target_sources(pico_http_lwip_raw PUBLIC
    FILE_SET HEADERS
    BASE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/include
    FILES
        include/pico_http/tcp/lwip_raw/lwip_platform.hpp
        include/pico_http/tcp/lwip_raw/lwip_raw_transport.hpp
)

target_include_directories(pico_http_lwip_raw PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_compile_features(pico_http_lwip_raw PUBLIC cxx_std_20)

target_link_libraries(pico_http_lwip_raw PUBLIC
    pico_http::tcp
    pico_http::lwipopts_assertions
)

# lwIP comes from the Pico SDK in firmware and otherwise from targets this
# build links locally. Build-local targets are not exported: a package's
# lwip_raw component takes lwIP from its consumer (see the root
# CMakeLists.txt).
if(PICO_HTTP_BUILD_FIRMWARE)
    # Propagate application lwIP options with the SDK INTERFACE libraries so
    # each target compiling lwIP sources receives the configuration.
    target_link_libraries(pico_http_lwip_raw PUBLIC ${PICO_LWIPOPTS_TARGET})

    target_link_libraries(pico_http_lwip_raw PRIVATE
        pico_http_strict
    )

    # lwIP headers and sources come from the SDK; this build supplies them
    # only through its lwIP targets. The family helper hides SDK targets
    # during export and restores them after the consumer calls
    # pico_sdk_init().
    pico_family_sdk_link_libraries(pico_http_lwip_raw
        PUBLIC
            pico_lwip_core
            pico_lwip_arch
    )
else()
    target_link_libraries(pico_http_lwip_raw PRIVATE
        pico_http_strict
    )
    if(PICO_HTTP_LWIP_TARGET)
        # The targets supply lwIP's core sources, the port's arch/ headers
        # and, unless PICO_LWIPOPTS_TARGET names it, lwipopts.h.
        set(pico_http_lwip_targets ${PICO_HTTP_LWIP_TARGET}
            ${PICO_LWIPOPTS_TARGET})
        foreach(pico_http_lwip_target IN LISTS pico_http_lwip_targets)
            target_link_libraries(pico_http_lwip_raw PUBLIC
                $<BUILD_LOCAL_INTERFACE:${pico_http_lwip_target}>)
        endforeach()
    else()
        # The host tests' lwIP, which carries its own lwipopts.h.
        target_link_libraries(pico_http_lwip_raw PUBLIC
            $<BUILD_LOCAL_INTERFACE:pico_http_host_lwip>)
    endif()
endif()
