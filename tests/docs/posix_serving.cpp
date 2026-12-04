// SPDX-License-Identifier: MIT
#include <atomic>
#include <memory>
#include <pico_http/pico_http.hpp>
#include <pico_http/tcp/posix/posix_transport.hpp>
#include <utility>

namespace doc_examples {
void posix_serving() {
#include "posix_serving.inc"
}
}  // namespace doc_examples
