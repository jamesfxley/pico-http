// SPDX-License-Identifier: MIT
#pragma once

#include "pico_http/tcp/lwip_pico_cyw43/lwip_pico_cyw43_platform.hpp"
#include "pico_http/tcp/lwip_raw/lwip_raw_transport.hpp"

/// \file lwip_pico_cyw43_transport.hpp
/// LwipRawTransport bound to LwipPicoCyw43Platform.

namespace pico_http {

namespace detail {

/// Holds the platform so it is constructed before, and destroyed after, the
/// transport base that uses it.
struct LwipPicoCyw43PlatformHolder {
    /// The platform the transport base is given.
    LwipPicoCyw43Platform platform;
};

}  // namespace detail

/// Firmware transport over raw lwIP and the cyw43 async context.
class LwipPicoCyw43Transport final
    : private detail::LwipPicoCyw43PlatformHolder,
      public LwipRawTransport {
   public:
    LwipPicoCyw43Transport();
};

}  // namespace pico_http
