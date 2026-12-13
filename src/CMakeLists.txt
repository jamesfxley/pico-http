# The core, its profile and its headers come from emb-http. This tree holds
# the transports and the lwIP configuration that bind it to a network stack.

# The lwIP assertions and the reference configuration link the target that
# carries emb-http's profile macros.
add_subdirectory(lwipopts)
add_subdirectory(lwipopts_reference)

# The application selects one lwIP configuration shared by networking
# libraries (AR-10).
if(PICO_HTTP_BUILD_FIRMWARE)
    pico_family_require_lwipopts_target(pico-http
        FALLBACK pico_http_lwipopts_fallback)
endif()

add_subdirectory(tcp)
