# The reference configuration against the active profile. It needs no lwIP: the
# test reads the option macros the header defines.
house_cxx_add_module_test(pico_http lwipopts_fallback
    SOURCES lwipopts_reference_test.cpp
)
