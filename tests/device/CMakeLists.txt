pico_family_add_device_test(pico_http_device_tests
    PACKAGE pico_http
    SOURCES main.cpp
    LIBRARIES pico_http::lwip_pico_cyw43 emb_http::core ${PICO_LWIPOPTS_TARGET})
