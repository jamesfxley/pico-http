# Transport over non-blocking POSIX sockets, driven by the application through
# poll_once(). It needs no external library and no Pico SDK header, so the
# package exports it with the other host targets.
add_library(pico_http_posix STATIC
    posix_transport.cpp
)
add_library(pico_http::posix ALIAS pico_http_posix)

target_sources(pico_http_posix PUBLIC
    FILE_SET HEADERS
    BASE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/include
    FILES
        include/pico_http/tcp/posix/posix_transport.hpp
)

target_include_directories(pico_http_posix PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_compile_features(pico_http_posix PUBLIC cxx_std_20)

target_link_libraries(pico_http_posix PUBLIC
    pico_http::tcp
)

target_link_libraries(pico_http_posix PRIVATE
    pico_http_strict
)
