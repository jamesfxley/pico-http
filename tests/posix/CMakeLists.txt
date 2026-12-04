# Host tests of pico_http::posix over loopback sockets. They need no lwIP.
find_package(Threads REQUIRED)

house_cxx_add_module_test(pico_http posix
    SOURCES
        posix_transport_test.cpp
        posix_http_test.cpp
        peer.cpp
    LIBRARIES
        pico_http::posix
        pico_http::http
        pico_util::heap
        Threads::Threads
)
