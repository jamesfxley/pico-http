// SPDX-License-Identifier: MIT
#include "pico_http/tcp/lwip_pico_cyw43/lwip_pico_cyw43_transport.hpp"

#include "pico_http/tcp/lwip_raw/lwip_raw_transport.hpp"

namespace pico_http {

LwipPicoCyw43Transport::LwipPicoCyw43Transport() : LwipRawTransport(platform) {}

}  // namespace pico_http
