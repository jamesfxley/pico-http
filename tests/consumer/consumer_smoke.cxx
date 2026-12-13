// SPDX-License-Identifier: MIT
// Profile values must arrive through emb_http::config, which the installed
// package finds. EXPECT_P8 selects the independent expectations for this
// installed package.
#include <cstddef>
#include <cstdio>
#include <memory>

#include "emb_http/emb_http.hpp"
#include "emb_http/testing/fake_tcp_transport.hpp"
#ifdef CONSUMER_POSIX
#include "pico_http/tcp/posix/posix_transport.hpp"
#endif

namespace {

using Profile = EMB_HTTP_ACTIVE_PROFILE;

#ifdef EXPECT_P8
static_assert(emb_http::ADVERTISED_RX_WINDOW == 4 * emb_http::TCP_MSS_BYTES,
              "p8-rp2350 package must give the consumer a 4xMSS window");
static_assert(Profile::Limits::MAX_BUFFERED_BODY == 8192,
              "p8-rp2350 package must give the consumer the 8 KiB body cap");
#else
static_assert(emb_http::ADVERTISED_RX_WINDOW == 2 * emb_http::TCP_MSS_BYTES,
              "default package must give the consumer a 2xMSS window");
static_assert(Profile::Limits::MAX_BUFFERED_BODY == 2048,
              "default package must give the consumer the 2 KiB body cap");
#endif

static_assert(
    Profile::RX_CAPACITY == emb_http::ADVERTISED_RX_WINDOW,
    "consumer's RX capacity must match the advertised window (emb_http:AR-6)");

}  // namespace

int main() {
    std::printf("rx_window=%zu buffered_body=%zu\n",
                emb_http::ADVERTISED_RX_WINDOW,
                static_cast<std::size_t>(Profile::Limits::MAX_BUFFERED_BODY));

    // Construction compares the consumer layout with the core's archive,
    // including profile fields the assertions above do not check. It runs
    // over the fake transport that emb-http ships, which the package must
    // find.
    emb_http::HttpService service(
        std::make_unique<emb_http::testing::FakeTcpTransport>());
    if (!service.start(80)) {
        std::puts("the HttpService of the installed packages did not start");
        return 1;
    }
    service.stop();

#ifdef CONSUMER_POSIX
    // The Linux host package carries the POSIX transport. Listening on an
    // ephemeral port and polling once checks its archive linkage.
    pico_http::PosixTransport posix;
    if (!posix.listen(0) || posix.bound_port() == 0 ||
        posix.poll_once(0) != pico_http::PollStatus::IDLE) {
        std::puts("the installed package's PosixTransport did not run");
        return 1;
    }

    // The package's transport serves the core's service.
    emb_http::HttpService served(std::make_unique<pico_http::PosixTransport>());
    if (!served.start(0)) {
        std::puts("the installed package's PosixTransport did not serve");
        return 1;
    }
    served.stop();
#endif
    return 0;
}
