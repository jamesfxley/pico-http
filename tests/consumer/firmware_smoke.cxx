// SPDX-License-Identifier: MIT
// The installed firmware links after SDK initialisation (AR-12).
#include "pico_http/tcp/lwip_pico_cyw43/default_service.hpp"

int main() {
    auto service = pico_http::make_http_service();
    return service ? 0 : 1;
}
