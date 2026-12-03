// SPDX-License-Identifier: MIT
#include "pico_http/tcp/lwip_pico_cyw43/default_service.hpp"

#include <memory>

#include "pico_http/http/http_service.hpp"
#include "pico_http/tcp/lwip_pico_cyw43/lwip_pico_cyw43_transport.hpp"

namespace pico_http {

std::unique_ptr<HttpService> make_http_service() {
    return std::make_unique<HttpService>(
        std::make_unique<LwipPicoCyw43Transport>());
}

}  // namespace pico_http
