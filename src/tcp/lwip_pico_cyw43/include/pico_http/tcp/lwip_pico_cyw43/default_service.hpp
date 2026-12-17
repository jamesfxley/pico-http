// SPDX-License-Identifier: MIT
#pragma once

#include <memory>

#include "emb_http/http/http_service.hpp"

namespace pico_http {

/// Returns a service with LwipPicoCyw43Transport. Linking
/// pico_http::lwip_pico_cyw43 defines it; it exists only in firmware builds.
std::unique_ptr<emb_http::HttpService> make_http_service();

}  // namespace pico_http
