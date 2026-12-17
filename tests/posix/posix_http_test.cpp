// SPDX-License-Identifier: MIT
#include <gtest/gtest.h>
#include <sys/types.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "emb_http/http/http_service.hpp"
#include "emb_http/http/message.hpp"
#include "emb_util/bytes/as_bytes.hpp"
#include "peer.hpp"
#include "pico_http/tcp/posix/posix_transport.hpp"
#include "support.hpp"

/// \file posix_http_test.cpp
/// HttpService served over PosixTransport and real loopback sockets: the
/// layers meet as they do in an application. Requirement IDs refer to
/// docs/technical-specification.md: emb_http:AR-9 deferred completion,
/// emb_http:TR-5 drain close.

namespace {

using emb_http::Disposition;
using emb_http::HTTPRequestView;
using emb_http::HTTPResponse;
using emb_http::HttpService;
using emb_http::RequestId;
using pico_http::PosixTransport;
using pico_http::posix_test::Peer;
using pico_http::posix_test::pump_until;

constexpr std::chrono::milliseconds PROMPT{2000};
constexpr std::string_view GET_HELLO = "GET /hello HTTP/1.1\r\nHost: x\r\n\r\n";
constexpr std::string_view GET_HELLO_CLOSE =
    "GET /hello HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
constexpr std::string_view GET_LATER = "GET /later HTTP/1.1\r\nHost: x\r\n\r\n";

// What a deferring handler keeps: the request, until a thread answers it.
struct Deferred {
    RequestId request;

    static void fill(void* /*ctx*/, HTTPResponse& response) {
        response.set_body("done", "text/plain");
    }
};

class PosixHttpTest : public ::testing::Test {
   public:
    void SetUp() override {
        auto owned = std::make_unique<PosixTransport>();
        transport_ = owned.get();
        service_ = std::make_unique<HttpService>(std::move(owned));
        ASSERT_TRUE(service_->add_route(
            "GET", "/hello",
            [](const HTTPRequestView&, HTTPResponse& response) {
                response.set_body("world", "text/plain");
                return Disposition::COMPLETE;
            }));
        ASSERT_TRUE(service_->add_route(
            "GET", "/later",
            [this](const HTTPRequestView& request, HTTPResponse&) {
                deferred_.request = request.request;
                return Disposition::PENDING;
            }));
        ASSERT_TRUE(service_->start(0));
        ASSERT_NE(transport_->bound_port(), 0U);
    }

    // Read from the peer into `text` until it ends with `suffix`.
    bool read_until(const Peer& peer, std::string& text,
                    std::string_view suffix) const {
        return pump_until(*transport_, [&] {
            std::array<std::uint8_t, 1024> buffer{};
            const ssize_t count = peer.try_recv(buffer);
            for (ssize_t i = 0; i < count; ++i) {
                text.push_back(
                    static_cast<char>(buffer[static_cast<std::size_t>(i)]));
            }
            return text.size() >= suffix.size() &&
                   std::string_view(text).ends_with(suffix);
        });
    }

    PosixTransport* transport_ = nullptr;
    std::unique_ptr<HttpService> service_;
    Deferred deferred_;
};

TEST_F(PosixHttpTest, ServesAKeepAliveConnectionOverSockets) {
    const Peer peer(transport_->bound_port());
    ASSERT_TRUE(peer.connected());
    for (int request = 0; request < 2; ++request) {
        ASSERT_EQ(peer.try_send(emb_util::as_bytes(GET_HELLO)),
                  static_cast<ssize_t>(GET_HELLO.size()));
        std::string text;
        ASSERT_TRUE(read_until(peer, text, "world"));
        EXPECT_TRUE(text.starts_with("HTTP/1.1 200 OK"));
    }
    EXPECT_EQ(service_->statistics().requests_completed, 2U);
    EXPECT_EQ(service_->active_connections(), 1U);
}

// emb_http:TR-5: a response with Connection: close drain-closes. The server
// sends FIN after the body, and the peer's close completes it as SERVER_CLOSED.
TEST_F(PosixHttpTest, ConnectionCloseDrainsThenClosesAsServerClosed) {
    Peer peer(transport_->bound_port());
    ASSERT_TRUE(peer.connected());
    ASSERT_EQ(peer.try_send(emb_util::as_bytes(GET_HELLO_CLOSE)),
              static_cast<ssize_t>(GET_HELLO_CLOSE.size()));
    std::string text;
    ASSERT_TRUE(read_until(peer, text, "world"));

    bool end_of_stream = false;
    ASSERT_TRUE(pump_until(*transport_, [&] {
        std::array<std::uint8_t, 16> buffer{};
        end_of_stream = end_of_stream || peer.try_recv(buffer) == 0;
        return end_of_stream;
    }));
    peer.close();
    ASSERT_TRUE(pump_until(*transport_, [&] {
        return service_->statistics().disconnect_server_closed == 1;
    }));
    EXPECT_EQ(service_->statistics().disconnect_timeout_drain, 0U);
    EXPECT_EQ(service_->active_connections(), 0U);
}

// emb_http:AR-9: respond() from another thread publishes under the completion
// lock and wakes the polling thread, which sends.
TEST_F(PosixHttpTest, ADeferredResponseCompletedFromAnotherThreadIsSent) {
    const Peer peer(transport_->bound_port());
    ASSERT_TRUE(peer.connected());
    ASSERT_EQ(peer.try_send(emb_util::as_bytes(GET_LATER)),
              static_cast<ssize_t>(GET_LATER.size()));
    ASSERT_TRUE(
        pump_until(*transport_, [&] { return deferred_.request.valid(); }));

    const auto start = std::chrono::steady_clock::now();
    bool recorded = false;
    std::thread completer([&] {
        recorded =
            service_->respond(deferred_.request, &Deferred::fill, nullptr);
    });
    // The timeout is far longer than the bound below, so only the wake-up can
    // end a wait in time.
    std::string text;
    while (!std::string_view(text).ends_with("done") &&
           std::chrono::steady_clock::now() - start < PROMPT) {
        transport_->poll_once(4000);
        std::array<std::uint8_t, 1024> buffer{};
        const ssize_t count = peer.try_recv(buffer);
        for (ssize_t i = 0; i < count; ++i) {
            text.push_back(
                static_cast<char>(buffer[static_cast<std::size_t>(i)]));
        }
    }
    completer.join();
    EXPECT_TRUE(recorded);
    EXPECT_TRUE(std::string_view(text).ends_with("done"));
    EXPECT_LT(std::chrono::steady_clock::now() - start, PROMPT);
}

}  // namespace
