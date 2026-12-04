# The examples are compiled without linking, so the firmware factory and the
# POSIX transport need only their declarations, which are portable. Neither
# target is built on every host, so their header directories are added here.
# The harness reads the document blocks at configure time.
house_cxx_add_doc_examples(pico_http_doc_examples PACKAGE pico_http
    DOCUMENTS ${PROJECT_SOURCE_DIR}/README.md
              ${PROJECT_SOURCE_DIR}/docs/usage-guide.md
    HARNESS_DIR ${CMAKE_CURRENT_SOURCE_DIR}
    LIBRARIES pico_http::core pico_http::testing)

target_include_directories(pico_http_doc_examples PRIVATE
    ${PROJECT_SOURCE_DIR}/src/tcp/lwip_pico_cyw43/include
    ${PROJECT_SOURCE_DIR}/src/tcp/posix/include)
