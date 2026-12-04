# Pico glue for the generic lwIP transport: cyw43_arch, the async context, a
# critical section and the default service factory.
add_library(pico_http_lwip_pico_cyw43 STATIC
    default_service.cpp
    lwip_pico_cyw43_platform.cpp
    lwip_pico_cyw43_transport.cpp
)
add_library(pico_http::lwip_pico_cyw43 ALIAS pico_http_lwip_pico_cyw43)

# Apply -Werror per owned source so SDK and lwIP sources keep their
# diagnostics.
house_cxx_werror_sources(
    default_service.cpp
    lwip_pico_cyw43_platform.cpp
    lwip_pico_cyw43_transport.cpp
)

target_sources(pico_http_lwip_pico_cyw43 PUBLIC
    FILE_SET HEADERS
    BASE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/include
    FILES
        include/pico_http/tcp/lwip_pico_cyw43/default_service.hpp
        include/pico_http/tcp/lwip_pico_cyw43/lwip_pico_cyw43_platform.hpp
        include/pico_http/tcp/lwip_pico_cyw43/lwip_pico_cyw43_transport.hpp
)

target_include_directories(pico_http_lwip_pico_cyw43 PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_compile_features(pico_http_lwip_pico_cyw43 PUBLIC cxx_std_20)

target_link_libraries(pico_http_lwip_pico_cyw43 PUBLIC
    pico_http::http
    pico_http::lwip_raw
)

# The glue's own assertions read the application's lwipopts.h.
target_link_libraries(pico_http_lwip_pico_cyw43 PUBLIC ${PICO_LWIPOPTS_TARGET})

target_link_libraries(pico_http_lwip_pico_cyw43 PRIVATE
    pico_http_strict
)

# The family helper makes SDK links exportable; a private direct link would
# still expose unexported targets through LINK_ONLY.
pico_family_sdk_link_libraries(pico_http_lwip_pico_cyw43
    PUBLIC
        pico_lwip_nosys
        pico_cyw43_arch
        pico_cyw43_arch_lwip_threadsafe_background
    PRIVATE
        pico_stdlib
)
