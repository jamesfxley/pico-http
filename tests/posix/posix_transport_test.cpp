// SPDX-License-Identifier: MIT
#include "pico_http/tcp/posix/posix_transport.hpp"

#include <gtest/gtest.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <thread>
#include <vector>

#include "emb_http/config/sizing.hpp"
#include "emb_http/tcp/connection_id.hpp"
#include "emb_http/tcp/tcp_transport.hpp"
#include "emb_util/heap/heap_watermark.hpp"
#include "peer.hpp"
#include "support.hpp"

/// \file posix_transport_test.cpp
/// PosixTransport over loopback sockets, with a real peer socket as the far
/// end. Time is the real clock unless a test takes it over, and every wait is
/// a bounded polling loop, so a failure ends the test instead of hanging it.
///
/// Requirement IDs refer to docs/technical-specification.md: emb_http:AR-1
/// allocation, emb_http:AR-4 stale ids, emb_http:AR-5 backpressure,
/// AR-15 write sizing, AR-16 receive window, emb_http:AR-7 time base,
/// emb_http:AR-9 completion, emb_http:RR-3 refusal, emb_http:TR-1 to
/// emb_http:TR-6 timeouts.
///
/// The failure paths are tested through the peer's own behaviour, a reset or a
/// close, so a test fails when the transport reports the wrong reason or
/// misses the event, not when a call returns a particular errno.

namespace {

using emb_http::ADVERTISED_RX_WINDOW;
using emb_http::DisconnectReason;
using emb_http::DRAIN_LINGER_MS;
using emb_http::ITransportEvents;
using emb_http::MAX_CONNECTIONS;
using emb_http::TimeoutKind;
using emb_http::TX_RING_CAPACITY;
using emb_http::tcp::ConnectionId;
using pico_http::PollStatus;
using pico_http::PosixTransport;
using pico_http::posix_test::ClockedTransport;
using pico_http::posix_test::Peer;
using pico_http::posix_test::pump_until;

// A wait that a wake-up or deadline must cut short: the timeout is far longer
// than PROMPT, so a wait that ends in time was not the timeout.
constexpr std::uint32_t POLL_TIMEOUT_MS = 4000;
constexpr std::chrono::milliseconds PROMPT{2000};

// A byte of the test stream, so a reader can tell lost, repeated and
// reordered bytes from the right ones.
std::uint8_t stream_byte(std::size_t offset) {
    return static_cast<std::uint8_t>(((offset * 7U) + 3U) % 251U);
}

std::vector<std::uint8_t> stream_bytes(std::size_t offset, std::size_t count) {
    std::vector<std::uint8_t> bytes(count);
    for (std::size_t i = 0; i < count; ++i) {
        bytes[i] = stream_byte(offset + i);
    }
    return bytes;
}

// Append what the peer has received to `got`, until it has nothing more.
// Returns the last recv result: zero at the peer's FIN, otherwise -1.
ssize_t drain_peer(const Peer& peer, std::vector<std::uint8_t>& got) {
    std::array<std::uint8_t, 4096> buffer{};
    for (;;) {
        const ssize_t count = peer.try_recv(buffer);
        if (count <= 0) {
            return count;
        }
        got.insert(got.end(), buffer.begin(),
                   buffer.begin() + static_cast<std::ptrdiff_t>(count));
    }
}

// Records every event, and runs a hook for the ones a test reacts to.
class Recorder final : public ITransportEvents {
   public:
    struct Disconnect {
        ConnectionId id;
        DisconnectReason reason;
    };

    void on_connect(ConnectionId client) override {
        connects.push_back(client);
    }

    void on_disconnect(ConnectionId client, DisconnectReason reason) override {
        disconnects.push_back({client, reason});
    }

    void on_receive(ConnectionId /*client*/,
                    std::span<const std::uint8_t> data) override {
        received.insert(received.end(), data.begin(), data.end());
        unconsumed += data.size();
        max_unconsumed = std::max(max_unconsumed, unconsumed);
        if (receive_hook) {
            receive_hook();
        }
    }

    void on_writable(ConnectionId client, std::size_t sendable) override {
        ++writable_calls;
        empty_writable_calls += sendable == 0 ? 1U : 0U;
        if (writable_hook) {
            writable_hook(client, sendable);
        }
    }

    void on_refused() override { ++refused; }

    void on_poll() override {
        ++polls;
        poll_thread = std::this_thread::get_id();
    }

    std::vector<ConnectionId> connects;
    std::vector<Disconnect> disconnects;
    std::vector<std::uint8_t> received;
    std::size_t refused = 0;
    std::size_t polls = 0;
    std::size_t writable_calls = 0;
    // on_writable() calls that offered no space: a spurious wake-up of the
    // writer.
    std::size_t empty_writable_calls = 0;
    // Bytes delivered and not yet consumed, as the sink sees them
    // (AR-16).
    std::size_t unconsumed = 0;
    std::size_t max_unconsumed = 0;
    std::thread::id poll_thread;
    std::function<void(ConnectionId, std::size_t)> writable_hook;
    std::function<void()> receive_hook;
};

class PosixTransportTest : public ::testing::Test {
   public:
    void SetUp() override {
        transport.set_event_sink(&events);
        ASSERT_TRUE(transport.listen(0));
        ASSERT_NE(transport.bound_port(), 0U);
    }

    void TearDown() override { transport.close_server(); }

    // Connect a peer and wait until the transport has accepted it.
    std::unique_ptr<Peer> accept_peer(ConnectionId& id, int receive_buffer = 0,
                                      int send_buffer = 0) {
        auto peer = std::make_unique<Peer>(transport.bound_port(),
                                           receive_buffer, send_buffer);
        EXPECT_TRUE(peer->connected());
        const std::size_t before = events.connects.size();
        EXPECT_TRUE(pump_until(
            transport, [&] { return events.connects.size() > before; }));
        id = events.connects.back();
        return peer;
    }

    // Consume `bytes` and keep the sink's own account in step.
    void consume(ConnectionId id, std::size_t bytes) {
        events.unconsumed -= std::min(bytes, events.unconsumed);
        transport.consume(id, bytes);
    }

    [[nodiscard]] DisconnectReason last_reason() const {
        return events.disconnects.back().reason;
    }

    Recorder events;
    ClockedTransport transport;
};

// --- Listening and accepting ------------------------------------------------

TEST(PosixTransportListenTest, PollOnceBeforeListenReportsNotListening) {
    ClockedTransport transport;
    EXPECT_EQ(transport.poll_once(0), PollStatus::NOT_LISTENING);
    EXPECT_EQ(transport.bound_port(), 0U);
}

TEST_F(PosixTransportTest, ListenReportsTheEphemeralPortItBound) {
    EXPECT_NE(transport.bound_port(), 0U);
    EXPECT_FALSE(transport.listen(0)) << "a second listen must not rebind";
}

TEST_F(PosixTransportTest, ListenFailsForAPortInUse) {
    ClockedTransport other;
    EXPECT_FALSE(other.listen(transport.bound_port()));
    EXPECT_EQ(other.bound_port(), 0U);
}

TEST_F(PosixTransportTest, AcceptRaisesOnConnectWithALiveId) {
    ConnectionId id;
    const auto peer = accept_peer(id);
    ASSERT_EQ(events.connects.size(), 1U);
    EXPECT_TRUE(id.valid());
    EXPECT_TRUE(transport.is_open(id));
}

// --- Receiving --------------------------------------------------------------

TEST_F(PosixTransportTest, ReceiveDeliversThePeersBytesInOrder) {
    ConnectionId id;
    const auto peer = accept_peer(id);
    const std::vector<std::uint8_t> payload = stream_bytes(0, 1000);
    ASSERT_EQ(peer->try_send(payload), static_cast<ssize_t>(payload.size()));
    ASSERT_TRUE(pump_until(
        transport, [&] { return events.received.size() == payload.size(); }));
    EXPECT_EQ(events.received, payload);
}

// AR-16: the kernel owns the window, and the transport stops reading at
// one advertised window of unconsumed bytes.
TEST_F(PosixTransportTest, ReceiveWindowIsHeldWhileBytesAreUnconsumed) {
    ConnectionId id;
    const auto peer = accept_peer(id, 0, 4096);
    const std::vector<std::uint8_t> chunk(8192, 0x5A);
    std::size_t peer_sent = 0;
    int blocked_rounds = 0;
    for (int round = 0; round < 10000 && blocked_rounds < 3; ++round) {
        const ssize_t sent = peer->try_send(chunk);
        if (sent > 0) {
            peer_sent += static_cast<std::size_t>(sent);
            blocked_rounds = 0;
        } else if (errno == EAGAIN) {
            ++blocked_rounds;
        }
        transport.poll_once(1);
    }
    // The peer's own send blocked: the window it sees is closed.
    EXPECT_EQ(blocked_rounds, 3);
    EXPECT_GT(peer_sent, ADVERTISED_RX_WINDOW);
    // And the sink saw one window, no more.
    EXPECT_EQ(events.received.size(), ADVERTISED_RX_WINDOW);
    EXPECT_EQ(events.max_unconsumed, ADVERTISED_RX_WINDOW);

    // consume() reopens it: delivery resumes and the peer can send again.
    consume(id, ADVERTISED_RX_WINDOW);
    bool peer_resumed = false;
    ASSERT_TRUE(pump_until(transport, [&] {
        peer_resumed = peer_resumed || peer->try_send(chunk) > 0;
        return events.received.size() > ADVERTISED_RX_WINDOW && peer_resumed;
    }));
    EXPECT_LE(events.max_unconsumed, ADVERTISED_RX_WINDOW);
}

TEST_F(PosixTransportTest, PartialConsumeReopensOnlyTheConsumedBytes) {
    ConnectionId id;
    const auto peer = accept_peer(id);
    const std::vector<std::uint8_t> flood(ADVERTISED_RX_WINDOW * 2, 0x11);
    ASSERT_GT(peer->try_send(flood), 0);
    ASSERT_TRUE(pump_until(transport, [&] {
        return events.received.size() == ADVERTISED_RX_WINDOW;
    }));
    for (int i = 0; i < 20; ++i) {
        transport.poll_once(1);
    }
    ASSERT_EQ(events.received.size(), ADVERTISED_RX_WINDOW);

    consume(id, 100);
    ASSERT_TRUE(pump_until(transport, [&] {
        return events.received.size() == ADVERTISED_RX_WINDOW + 100;
    }));
    for (int i = 0; i < 20; ++i) {
        transport.poll_once(1);
    }
    EXPECT_EQ(events.received.size(), ADVERTISED_RX_WINDOW + 100);
}

// --- Sending ----------------------------------------------------------------

TEST_F(PosixTransportTest, SendReachesThePeer) {
    ConnectionId id;
    const auto peer = accept_peer(id);
    const std::vector<std::uint8_t> payload = stream_bytes(0, 300);
    EXPECT_EQ(transport.send(id, payload), payload.size());
    std::vector<std::uint8_t> got;
    ASSERT_TRUE(pump_until(transport, [&] {
        drain_peer(*peer, got);
        return got.size() == payload.size();
    }));
    EXPECT_EQ(got, payload);
}

TEST_F(PosixTransportTest, SendCreditIsTheRingsFreeSpace) {
    ConnectionId id;
    const auto peer = accept_peer(id);
    EXPECT_EQ(transport.send_credit(id), TX_RING_CAPACITY);
}

// AR-15: a send larger than the ring is accepted in part, and the
// writer resumes on on_writable().
TEST_F(PosixTransportTest, SendAcceptsPartiallyAndResumesOnWritable) {
    ConnectionId id;
    const auto peer = accept_peer(id);
    constexpr std::size_t TOTAL = (TX_RING_CAPACITY * 3) + 123;
    const std::vector<std::uint8_t> payload = stream_bytes(0, TOTAL);
    std::size_t offset = 0;
    events.writable_hook = [&](ConnectionId client, std::size_t) {
        offset += transport.send(
            client, std::span<const std::uint8_t>(payload).subspan(offset));
    };

    offset = transport.send(id, payload);
    EXPECT_EQ(offset, TX_RING_CAPACITY);
    EXPECT_LT(offset, TOTAL);

    std::vector<std::uint8_t> got;
    ASSERT_TRUE(pump_until(transport, [&] {
        drain_peer(*peer, got);
        return got.size() == TOTAL;
    }));
    EXPECT_EQ(got, payload);
    EXPECT_EQ(offset, TOTAL);
    EXPECT_GE(events.writable_calls, 3U);
}

// Fill the connection until the ring stops draining: the peer reads nothing
// and its small receive buffer leaves the kernel little room. Returns the
// bytes the transport accepted, which are the first bytes of the stream.
std::size_t fill_until_blocked(PosixTransport& transport, ConnectionId id) {
    std::size_t accepted = 0;
    for (int round = 0; round < 100000; ++round) {
        const std::vector<std::uint8_t> chunk = stream_bytes(accepted, 2048);
        const std::size_t taken = transport.send(id, chunk);
        accepted += taken;
        transport.poll_once(0);
        if (taken == 0 && transport.send_credit(id) == 0) {
            break;
        }
    }
    return accepted;
}

// AR-15: bytes the transport accepted are never dropped, even when the
// peer stops reading and the ring fills.
TEST_F(PosixTransportTest, AcceptedBytesSurviveAPeerThatStopsReading) {
    ConnectionId id;
    const auto peer = accept_peer(id, 4096);
    const std::size_t accepted = fill_until_blocked(transport, id);
    ASSERT_GT(accepted, TX_RING_CAPACITY);
    EXPECT_EQ(transport.send_credit(id), 0U);
    EXPECT_EQ(transport.send(id, stream_bytes(accepted, 1)), 0U);

    std::vector<std::uint8_t> got;
    ASSERT_TRUE(pump_until(transport, [&] {
        drain_peer(*peer, got);
        return got.size() >= accepted;
    }));
    EXPECT_EQ(got, stream_bytes(0, accepted));
    EXPECT_EQ(transport.send_credit(id), TX_RING_CAPACITY);
}

// --- Closing ----------------------------------------------------------------

// emb_http:TR-5: close_client() delivers every queued byte, then closes.
TEST_F(PosixTransportTest, CloseClientDeliversQueuedBytesThenCloses) {
    transport.use_fake_clock(0);  // the linger must not run out meanwhile
    ConnectionId id;
    const auto peer = accept_peer(id, 4096);
    const std::size_t accepted = fill_until_blocked(transport, id);
    ASSERT_GT(accepted, TX_RING_CAPACITY);

    transport.close_client(id);
    EXPECT_TRUE(transport.is_open(id)) << "the close waits for the drain";
    EXPECT_EQ(transport.send(id, stream_bytes(accepted, 1)), 0U);
    EXPECT_EQ(transport.send_credit(id), 0U);

    std::vector<std::uint8_t> got;
    bool end_of_stream = false;
    ASSERT_TRUE(pump_until(transport, [&] {
        end_of_stream = end_of_stream || drain_peer(*peer, got) == 0;
        return end_of_stream;
    }));
    EXPECT_EQ(got, stream_bytes(0, accepted));

    // The peer's close completes it.
    EXPECT_TRUE(events.disconnects.empty());
    peer->close();
    ASSERT_TRUE(
        pump_until(transport, [&] { return !events.disconnects.empty(); }));
    EXPECT_EQ(last_reason(), DisconnectReason::SERVER_CLOSED);
    EXPECT_FALSE(transport.is_open(id));
}

TEST_F(PosixTransportTest, CloseClientWithAnEmptyRingSendsFinAtOnce) {
    ConnectionId id;
    const auto peer = accept_peer(id);
    transport.close_client(id);
    std::vector<std::uint8_t> got;
    ASSERT_TRUE(
        pump_until(transport, [&] { return drain_peer(*peer, got) == 0; }));
    EXPECT_TRUE(transport.is_open(id));
}

// emb_http:TR-5: a peer that never closes is cut off when the linger expires.
TEST_F(PosixTransportTest, DrainLingerExpiryTearsDownWithTimeoutDrain) {
    transport.use_fake_clock(5000);
    ConnectionId id;
    const auto peer = accept_peer(id);
    transport.close_client(id);

    transport.advance(DRAIN_LINGER_MS - 1);
    transport.poll_once(0);
    EXPECT_TRUE(transport.is_open(id));

    transport.advance(1);
    transport.poll_once(0);
    EXPECT_FALSE(transport.is_open(id));
    ASSERT_EQ(events.disconnects.size(), 1U);
    EXPECT_EQ(last_reason(), DisconnectReason::TIMEOUT_DRAIN);
}

// emb_http:TR-5: the transport arms the linger itself, so a caller cannot.
TEST_F(PosixTransportTest, ArmTimeoutIgnoresDrain) {
    transport.use_fake_clock(0);
    ConnectionId id;
    const auto peer = accept_peer(id);
    transport.arm_timeout(id, TimeoutKind::DRAIN, 10);
    transport.advance(1000);
    transport.poll_once(0);
    EXPECT_TRUE(transport.is_open(id));
}

TEST_F(PosixTransportTest, PeerCloseReportsPeerClosed) {
    ConnectionId id;
    const auto peer = accept_peer(id);
    peer->close();
    ASSERT_TRUE(
        pump_until(transport, [&] { return !events.disconnects.empty(); }));
    EXPECT_EQ(last_reason(), DisconnectReason::PEER_CLOSED);
    EXPECT_FALSE(transport.is_open(id));
}

TEST_F(PosixTransportTest, PeerResetReportsPeerReset) {
    ConnectionId id;
    const auto peer = accept_peer(id);
    peer->reset();
    ASSERT_TRUE(
        pump_until(transport, [&] { return !events.disconnects.empty(); }));
    EXPECT_EQ(last_reason(), DisconnectReason::PEER_RESET);
}

// AR-16 holds reading off, but a reset must still be noticed.
TEST_F(PosixTransportTest, PeerResetIsSeenWhileTheWindowIsHeld) {
    ConnectionId id;
    const auto peer = accept_peer(id);
    const std::vector<std::uint8_t> flood(ADVERTISED_RX_WINDOW * 2, 0x22);
    ASSERT_GT(peer->try_send(flood), 0);
    ASSERT_TRUE(pump_until(transport, [&] {
        return events.received.size() == ADVERTISED_RX_WINDOW;
    }));
    peer->reset();
    ASSERT_TRUE(
        pump_until(transport, [&] { return !events.disconnects.empty(); }));
    EXPECT_EQ(last_reason(), DisconnectReason::PEER_RESET);
}

TEST_F(PosixTransportTest, CloseServerTearsEveryConnectionDownAsServerClosed) {
    std::vector<std::unique_ptr<Peer>> peers;
    for (std::size_t i = 0; i < 3; ++i) {
        ConnectionId id;
        peers.push_back(accept_peer(id));
    }
    const std::uint16_t port = transport.bound_port();
    transport.close_server();

    ASSERT_EQ(events.disconnects.size(), 3U);
    for (const Recorder::Disconnect& disconnect : events.disconnects) {
        EXPECT_EQ(disconnect.reason, DisconnectReason::SERVER_CLOSED);
        EXPECT_FALSE(transport.is_open(disconnect.id));
    }
    EXPECT_EQ(transport.poll_once(0), PollStatus::NOT_LISTENING);
    EXPECT_EQ(transport.bound_port(), 0U);

    std::vector<std::uint8_t> got;
    for (const auto& peer : peers) {
        EXPECT_EQ(drain_peer(*peer, got), 0) << "each peer sees the FIN";
    }
    const Peer late(port);
    EXPECT_FALSE(late.connected()) << "nothing listens any more";
}

// --- Capacity and stale ids -------------------------------------------------

// emb_http:RR-3, emb_http:OR-1: the connection past the cap is refused with
// RST, and the others are unaffected.
TEST_F(PosixTransportTest, ASlotShortageRefusesTheExtraConnection) {
    std::vector<std::unique_ptr<Peer>> peers;
    std::vector<ConnectionId> ids;
    for (std::size_t i = 0; i < MAX_CONNECTIONS; ++i) {
        ConnectionId id;
        peers.push_back(accept_peer(id));
        ids.push_back(id);
    }
    ASSERT_EQ(events.refused, 0U);

    const Peer extra(transport.bound_port());
    ASSERT_TRUE(extra.connected());
    ASSERT_TRUE(pump_until(transport, [&] { return events.refused == 1; }));
    std::array<std::uint8_t, 16> buffer{};
    ssize_t result = -1;
    ASSERT_TRUE(pump_until(transport, [&] {
        result = extra.try_recv(buffer);
        return result != -1 || errno != EAGAIN;
    }));
    EXPECT_EQ(result, -1);
    EXPECT_EQ(errno, ECONNRESET);
    EXPECT_EQ(events.connects.size(), MAX_CONNECTIONS);
    EXPECT_TRUE(events.disconnects.empty());

    const std::vector<std::uint8_t> hello = stream_bytes(0, 1);
    EXPECT_EQ(transport.send(ids.front(), hello), 1U);
}

// emb_http:AR-4: a stale id does nothing, including after its slot is reused.
TEST_F(PosixTransportTest, StaleIdsAreInert) {
    ConnectionId stale;
    {
        const auto peer = accept_peer(stale);
        peer->close();
        ASSERT_TRUE(
            pump_until(transport, [&] { return !events.disconnects.empty(); }));
    }
    ConnectionId fresh;
    const auto peer = accept_peer(fresh);
    ASSERT_EQ(fresh.slot(), stale.slot()) << "the slot is reused";
    ASSERT_NE(fresh.generation(), stale.generation());

    const std::vector<std::uint8_t> data = stream_bytes(0, 8);
    EXPECT_FALSE(transport.is_open(stale));
    EXPECT_EQ(transport.send(stale, data), 0U);
    EXPECT_EQ(transport.send_credit(stale), 0U);
    transport.consume(stale, 8);
    transport.arm_timeout(stale, TimeoutKind::IDLE, 0);
    transport.clear_timeout(stale);
    transport.close_client(stale);
    transport.poll_once(0);
    EXPECT_TRUE(transport.is_open(fresh));
    EXPECT_EQ(events.disconnects.size(), 1U);
}

// --- Timeouts ---------------------------------------------------------------

// emb_http:TR-1 to emb_http:TR-4, emb_http:TR-6: each deadline kind tears down
// with its own reason, not before its time.
TEST_F(PosixTransportTest, EachTimeoutKindTearsDownWithItsReason) {
    struct Case {
        TimeoutKind kind;
        DisconnectReason reason;
    };

    const std::array<Case, 5> cases{{
        {.kind = TimeoutKind::HEADER,
         .reason = DisconnectReason::TIMEOUT_HEADER},
        {.kind = TimeoutKind::BODY, .reason = DisconnectReason::TIMEOUT_BODY},
        {.kind = TimeoutKind::IDLE, .reason = DisconnectReason::TIMEOUT_IDLE},
        {.kind = TimeoutKind::WRITE, .reason = DisconnectReason::TIMEOUT_WRITE},
        {.kind = TimeoutKind::HANDLER,
         .reason = DisconnectReason::TIMEOUT_HANDLER},
    }};
    transport.use_fake_clock(1000);
    for (const Case& test_case : cases) {
        SCOPED_TRACE(static_cast<int>(test_case.kind));
        ConnectionId id;
        const auto peer = accept_peer(id);
        const std::size_t before = events.disconnects.size();
        transport.arm_timeout(id, test_case.kind, 100);
        transport.advance(99);
        transport.poll_once(0);
        EXPECT_TRUE(transport.is_open(id)) << "fired early";
        transport.advance(1);
        transport.poll_once(0);
        EXPECT_FALSE(transport.is_open(id));
        ASSERT_EQ(events.disconnects.size(), before + 1);
        EXPECT_EQ(last_reason(), test_case.reason);
    }
}

TEST_F(PosixTransportTest, ArmTimeoutReplacesTheDeadlineAndClearDisarmsIt) {
    transport.use_fake_clock(0);
    ConnectionId id;
    const auto peer = accept_peer(id);
    transport.arm_timeout(id, TimeoutKind::IDLE, 100);
    transport.arm_timeout(id, TimeoutKind::HEADER, 500);
    transport.advance(300);
    transport.poll_once(0);
    EXPECT_TRUE(transport.is_open(id)) << "the second arm replaced the first";

    transport.clear_timeout(id);
    transport.advance(10000);
    transport.poll_once(0);
    EXPECT_TRUE(transport.is_open(id));
}

// emb_http:AR-7: the 32-bit millisecond clock wraps without firing early or
// late.
TEST_F(PosixTransportTest, DeadlinesHoldAcrossTheClockWrap) {
    transport.use_fake_clock(UINT32_MAX - 15U);
    ConnectionId id;
    const auto peer = accept_peer(id);
    transport.arm_timeout(id, TimeoutKind::IDLE, 100);
    transport.advance(99);
    transport.poll_once(0);
    EXPECT_TRUE(transport.is_open(id));
    transport.advance(1);
    transport.poll_once(0);
    EXPECT_FALSE(transport.is_open(id));
    EXPECT_EQ(last_reason(), DisconnectReason::TIMEOUT_IDLE);
}

// poll_once() sleeps until the nearest deadline rather than the whole timeout,
// on the real clock (emb_http:AR-7).
TEST_F(PosixTransportTest, PollOnceWakesForTheNearestDeadline) {
    ConnectionId id;
    const auto peer = accept_peer(id);
    transport.arm_timeout(id, TimeoutKind::IDLE, 50);
    const auto start = std::chrono::steady_clock::now();
    PollStatus status = PollStatus::IDLE;
    for (int i = 0; i < 100 && transport.is_open(id); ++i) {
        status = transport.poll_once(POLL_TIMEOUT_MS);
    }
    const auto waited = std::chrono::steady_clock::now() - start;
    EXPECT_FALSE(transport.is_open(id));
    EXPECT_EQ(status, PollStatus::ACTIVE);
    EXPECT_EQ(last_reason(), DisconnectReason::TIMEOUT_IDLE);
    EXPECT_LT(waited, PROMPT)
        << "the call waited for its timeout, not the deadline";
}

TEST_F(PosixTransportTest, PollOnceReturnsIdleAtTheTimeoutWithNothingToDo) {
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(transport.poll_once(20), PollStatus::IDLE);
    EXPECT_GE(std::chrono::steady_clock::now() - start,
              std::chrono::milliseconds(15));
}

// --- Completion and wake-up -------------------------------------------------

// emb_http:AR-9: signal_completion() from another thread wakes poll_once(), and
// on_poll() runs on the polling thread.
TEST_F(PosixTransportTest, SignalFromAnotherThreadWakesPollOnce) {
    const auto start = std::chrono::steady_clock::now();
    std::thread signaller([&] { transport.signal_completion(); });
    const PollStatus status = transport.poll_once(POLL_TIMEOUT_MS);
    signaller.join();
    EXPECT_LT(std::chrono::steady_clock::now() - start, PROMPT)
        << "the call slept through the wake-up";
    EXPECT_EQ(status, PollStatus::ACTIVE);
    EXPECT_EQ(events.polls, 1U);
    EXPECT_EQ(events.poll_thread, std::this_thread::get_id());
}

// emb_http:AR-9: a flood of signals neither blocks the caller nor needs more
// than one on_poll().
TEST_F(PosixTransportTest, SignalCompletionNeverBlocksAndCoalesces) {
    constexpr int SIGNALS = 200000;  // far beyond a pipe's capacity
    for (int i = 0; i < SIGNALS; ++i) {
        transport.signal_completion();
    }
    EXPECT_EQ(transport.poll_once(0), PollStatus::ACTIVE);
    EXPECT_EQ(events.polls, 1U);
    EXPECT_EQ(transport.poll_once(0), PollStatus::IDLE);
    EXPECT_EQ(events.polls, 1U);
}

// emb_http:AR-9: the completion lock excludes other threads.
TEST_F(PosixTransportTest, CompletionLockExcludesOtherThreads) {
    constexpr int ROUNDS = 20000;
    int counter = 0;  // guarded by the completion lock
    const auto work = [&] {
        for (int i = 0; i < ROUNDS; ++i) {
            const emb_http::detail::CompletionLock lock(transport);
            ++counter;
        }
    };
    std::thread first(work);
    std::thread second(work);
    first.join();
    second.join();
    EXPECT_EQ(counter, 2 * ROUNDS);
}

// The state a signal handler reaches. Function-local, so no mutable global
// is visible outside this file.
std::atomic<PosixTransport*>& signalled_transport() {
    static std::atomic<PosixTransport*> target{nullptr};
    return target;
}

std::atomic<int>& errno_after_signal() {
    static std::atomic<int> value{0};
    return value;
}

// A handler may call signal_completion() (emb_http:AR-9).
extern "C" void signal_completion_handler(int /*signal*/) {
    errno = EXDEV;
    PosixTransport* const target = signalled_transport().load();
    if (target != nullptr) {
        target->signal_completion();
    }
    errno_after_signal().store(errno);
}

TEST_F(PosixTransportTest, SignalCompletionIsSafeFromASignalHandler) {
    const auto previous = std::signal(SIGINT, signal_completion_handler);
    ASSERT_NE(previous, SIG_ERR);
    signalled_transport().store(&transport);
    ASSERT_EQ(std::raise(SIGINT), 0);
    signalled_transport().store(nullptr);
    static_cast<void>(std::signal(SIGINT, previous));

    EXPECT_EQ(errno_after_signal().load(), EXDEV) << "errno must be preserved";
    EXPECT_EQ(transport.poll_once(0), PollStatus::ACTIVE);
    EXPECT_EQ(events.polls, 1U);
}

// --- Failures ---------------------------------------------------------------

// Send one byte at a time until the transport has recorded a failure on the
// connection, which shows as zero send credit. The kernel takes every byte
// until the failure, so only a recorded failure empties the credit, and the
// attempts stop at half the ring so that a ring filling with unsent bytes
// cannot pass for one. The transport is not polled, so it has not read the
// peer's end of stream. Returns whether a failure was recorded.
bool send_until_failed(PosixTransport& transport, ConnectionId id) {
    const std::array<std::uint8_t, 1> byte{0x42};
    for (std::size_t attempt = 0; attempt < TX_RING_CAPACITY / 2; ++attempt) {
        if (transport.send_credit(id) == 0) {
            return true;
        }
        static_cast<void>(transport.send(id, byte));
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return transport.send_credit(id) == 0;
}

// emb_http:OR-1: the peer's reset reaches send() as ECONNRESET. The failure
// waits for poll_once() to report it as PEER_RESET: send() must not run a
// callback.
TEST_F(PosixTransportTest, SendToAResetPeerFailsTheConnectionAsPeerReset) {
    ConnectionId id;
    const auto peer = accept_peer(id);
    peer->reset();
    ASSERT_TRUE(send_until_failed(transport, id));
    EXPECT_TRUE(events.disconnects.empty()) << "send() ran a callback";
    EXPECT_EQ(transport.send(id, stream_bytes(0, 4)), 0U);

    const auto start = std::chrono::steady_clock::now();
    transport.poll_once(POLL_TIMEOUT_MS);
    EXPECT_LT(std::chrono::steady_clock::now() - start, PROMPT)
        << "a recorded failure must not wait out the poll timeout";
    ASSERT_EQ(events.disconnects.size(), 1U);
    EXPECT_EQ(last_reason(), DisconnectReason::PEER_RESET);
    EXPECT_FALSE(transport.is_open(id));
}

// What closed_peer_scenario() reports, by name.
enum ScenarioResult : std::uint8_t {
    SCENARIO_OK,
    SCENARIO_SETUP_FAILED,
    SCENARIO_NO_FAILURE_RECORDED,
    SCENARIO_WRONG_REASON,
};

// A peer that closed answers our data with a reset, which reaches send() as
// EPIPE. Runs in a forked child, because a send that raises SIGPIPE ends the
// process under its default action: a regression then shows as the child's
// death, where in the test process it would end the whole run.
ScenarioResult closed_peer_scenario() {
    Recorder events;
    ClockedTransport transport;
    transport.set_event_sink(&events);
    if (!transport.listen(0)) {
        return SCENARIO_SETUP_FAILED;
    }
    const auto peer = std::make_unique<Peer>(transport.bound_port());
    if (!peer->connected() ||
        !pump_until(transport, [&] { return !events.connects.empty(); })) {
        return SCENARIO_SETUP_FAILED;
    }
    const ConnectionId id = events.connects.back();
    peer->close();
    if (!send_until_failed(transport, id)) {
        return SCENARIO_NO_FAILURE_RECORDED;
    }
    if (!pump_until(transport, [&] { return !events.disconnects.empty(); }) ||
        events.disconnects.back().reason != DisconnectReason::PEER_RESET) {
        return SCENARIO_WRONG_REASON;
    }
    return SCENARIO_OK;
}

// emb_http:OR-1: EPIPE is PEER_RESET like ECONNRESET, and send() raises no
// SIGPIPE (MSG_NOSIGNAL). The child reports its result through a pipe, so a
// child that died to a signal is the pipe closing with nothing written.
TEST(PosixTransportSignalTest, SendToAClosedPeerIsPeerResetAndRaisesNoSigpipe) {
    std::array<int, 2> ends{-1, -1};
    ASSERT_EQ(::pipe(ends.data()), 0);
    const auto child = ::fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        static_cast<void>(::close(ends[0]));
        // A regression ends this child by signal; it leaves no core file.
        const rlimit no_core{.rlim_cur = 0, .rlim_max = 0};
        static_cast<void>(setrlimit(RLIMIT_CORE, &no_core));
        const std::uint8_t result = closed_peer_scenario();
        ::_exit(::write(ends[1], &result, sizeof result) == 1 ? 0 : 1);
    }
    static_cast<void>(::close(ends[1]));
    std::uint8_t result = SCENARIO_SETUP_FAILED;
    const ssize_t got = ::read(ends[0], &result, sizeof result);
    static_cast<void>(::close(ends[0]));
    static_cast<void>(::waitpid(child, nullptr, 0));
    ASSERT_EQ(got, 1) << "the child died before it reported: SIGPIPE";
    EXPECT_EQ(result, static_cast<std::uint8_t>(SCENARIO_OK));
}

// emb_http:OR-1: the flush that poll_once() makes when a socket is writable
// meets the reset: the queued bytes are lost and the reason is PEER_RESET.
TEST_F(PosixTransportTest, AResetWhileBytesAreQueuedReportsPeerReset) {
    ConnectionId id;
    const auto peer = accept_peer(id, 4096);
    ASSERT_GT(fill_until_blocked(transport, id), TX_RING_CAPACITY);
    peer->reset();
    ASSERT_TRUE(
        pump_until(transport, [&] { return !events.disconnects.empty(); }));
    EXPECT_EQ(last_reason(), DisconnectReason::PEER_RESET);
}

// AR-15: a send that the ring accepts raises on_writable() at once,
// without waiting for the socket to become writable or for the poll timeout.
TEST_F(PosixTransportTest, OnWritableFollowsASendWithoutWaitingOutTheTimeout) {
    ConnectionId id;
    const auto peer = accept_peer(id);
    ASSERT_EQ(transport.send(id, stream_bytes(0, 10)), 10U);

    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(transport.poll_once(POLL_TIMEOUT_MS), PollStatus::ACTIVE);
    EXPECT_LT(std::chrono::steady_clock::now() - start, PROMPT)
        << "on_writable() waited for the poll timeout";
    EXPECT_EQ(events.writable_calls, 1U);
}

// AR-15: on_writable() offers space, so it is not raised while the ring
// is full.
TEST_F(PosixTransportTest, OnWritableIsNotRaisedWhileTheRingIsFull) {
    ConnectionId id;
    const auto peer = accept_peer(id, 4096);
    ASSERT_GT(fill_until_blocked(transport, id), TX_RING_CAPACITY);
    for (int i = 0; i < 20; ++i) {
        transport.poll_once(1);
    }
    EXPECT_EQ(events.empty_writable_calls, 0U);
}

// emb_http:TR-5: the transport reads and discards what the peer sends after
// close_client(), so a peer that keeps writing is not stalled and the sink
// hears nothing more from the connection.
TEST_F(PosixTransportTest, BytesSentDuringADrainAreReadAndDiscarded) {
    transport.use_fake_clock(0);
    ConnectionId id;
    const auto peer = accept_peer(id);
    transport.close_client(id);

    constexpr std::size_t TOTAL = 1U << 20U;
    const std::vector<std::uint8_t> chunk(ADVERTISED_RX_WINDOW, 0x33);
    std::size_t sent = 0;
    ASSERT_TRUE(pump_until(transport, [&] {
        const ssize_t count = peer->try_send(chunk);
        sent += count > 0 ? static_cast<std::size_t>(count) : 0U;
        return sent >= TOTAL;
    }));
    EXPECT_TRUE(events.received.empty());
    EXPECT_TRUE(transport.is_open(id)) << "the close waits for the peer's FIN";

    peer->close();
    ASSERT_TRUE(
        pump_until(transport, [&] { return !events.disconnects.empty(); }));
    EXPECT_EQ(last_reason(), DisconnectReason::SERVER_CLOSED);
    EXPECT_TRUE(events.received.empty());
}

// emb_http:TR-5: a linger that expires with bytes still queued ends in a reset,
// so the peer finds the connection broken instead of cleanly closed. The ring
// is full, so no FIN went out first and the peer is still established.
TEST_F(PosixTransportTest, DrainTimeoutResetsThePeer) {
    transport.use_fake_clock(0);
    ConnectionId id;
    const auto peer = accept_peer(id, 4096);
    ASSERT_GT(fill_until_blocked(transport, id), TX_RING_CAPACITY);
    transport.close_client(id);
    transport.advance(DRAIN_LINGER_MS);
    transport.poll_once(0);
    ASSERT_EQ(events.disconnects.size(), 1U);
    EXPECT_EQ(last_reason(), DisconnectReason::TIMEOUT_DRAIN);

    std::vector<std::uint8_t> got;
    ssize_t last = -1;
    int error = 0;
    ASSERT_TRUE(pump_until(transport, [&] {
        last = drain_peer(*peer, got);
        error = errno;
        return last == 0 || error != EAGAIN;
    }));
    EXPECT_EQ(last, -1) << "the peer saw an orderly close";
    EXPECT_EQ(error, ECONNRESET);
}

// emb_http:TR-5: a peer that never closes is reset when the linger expires,
// even with nothing queued. close_client() sends the FIN at once, so the peer
// reads the end of the stream first and stays silent. Its recv() reports that
// end for good, so the reset shows only as the socket error the peer fetches
// next: the peer's socket was in CLOSE_WAIT, so Linux reports EPIPE. An orderly
// close leaves no error.
TEST_F(PosixTransportTest, DrainTimeoutWithAnEmptyRingResetsThePeer) {
    transport.use_fake_clock(0);
    ConnectionId id;
    const auto peer = accept_peer(id);
    transport.close_client(id);
    std::vector<std::uint8_t> got;
    ASSERT_TRUE(
        pump_until(transport, [&] { return drain_peer(*peer, got) == 0; }));
    ASSERT_TRUE(transport.is_open(id)) << "the linger waits for the peer";
    ASSERT_EQ(peer->take_error(), 0);

    transport.advance(DRAIN_LINGER_MS);
    transport.poll_once(0);
    ASSERT_EQ(events.disconnects.size(), 1U);
    EXPECT_EQ(last_reason(), DisconnectReason::TIMEOUT_DRAIN);

    int error = 0;
    ASSERT_TRUE(pump_until(transport, [&] {
        error = peer->take_error();
        return error != 0;
    })) << "the peer saw an orderly close";
    EXPECT_TRUE(error == EPIPE || error == ECONNRESET) << error;
}

// emb_http:AR-4: a slot that a connection left with unconsumed bytes and a full
// ring serves the next connection from a clean state: all the ring's space and
// a whole receive window.
TEST_F(PosixTransportTest, AReusedSlotStartsClean) {
    ConnectionId first;
    {
        const auto peer = accept_peer(first, 4096);
        ASSERT_GT(fill_until_blocked(transport, first), TX_RING_CAPACITY);
        const std::vector<std::uint8_t> request = stream_bytes(0, 100);
        ASSERT_EQ(peer->try_send(request), 100);
        ASSERT_TRUE(pump_until(transport,
                               [&] { return events.received.size() == 100; }));
        peer->reset();
        ASSERT_TRUE(
            pump_until(transport, [&] { return !events.disconnects.empty(); }));
    }
    ConnectionId second;
    const auto peer = accept_peer(second);
    ASSERT_EQ(second.slot(), first.slot());
    EXPECT_EQ(transport.send_credit(second), TX_RING_CAPACITY);

    const std::size_t before = events.received.size();
    const std::vector<std::uint8_t> window(ADVERTISED_RX_WINDOW, 0x44);
    ASSERT_EQ(peer->try_send(window), static_cast<ssize_t>(window.size()));
    ASSERT_TRUE(pump_until(transport, [&] {
        return events.received.size() == before + ADVERTISED_RX_WINDOW;
    }));
}

// listen() sets SO_REUSEADDR, so a server restarted on its port does not wait
// for the TIME_WAIT that the side that closed first leaves behind.
TEST_F(PosixTransportTest, ListenAgainOnTheSamePortAfterAServerClose) {
    const std::uint16_t port = transport.bound_port();
    ConnectionId id;
    const auto peer = accept_peer(id);
    transport.close_client(id);  // we close first, so TIME_WAIT is ours
    std::vector<std::uint8_t> got;
    ASSERT_TRUE(
        pump_until(transport, [&] { return drain_peer(*peer, got) == 0; }));
    peer->close();
    ASSERT_TRUE(
        pump_until(transport, [&] { return !events.disconnects.empty(); }));
    EXPECT_EQ(last_reason(), DisconnectReason::SERVER_CLOSED);

    transport.close_server();
    EXPECT_TRUE(transport.listen(port));
    EXPECT_EQ(transport.bound_port(), port);
}

// emb_http:AR-7: a wake-up and an expired deadline in one call are both handled
// by it.
TEST_F(PosixTransportTest, ExpiredDeadlinesFireInTheCallThatAWakeUpEnds) {
    transport.use_fake_clock(0);
    ConnectionId id;
    const auto peer = accept_peer(id);
    transport.arm_timeout(id, TimeoutKind::IDLE, 100);
    transport.advance(100);
    transport.signal_completion();
    EXPECT_EQ(transport.poll_once(0), PollStatus::ACTIVE);
    EXPECT_FALSE(transport.is_open(id));
    EXPECT_EQ(last_reason(), DisconnectReason::TIMEOUT_IDLE);
    EXPECT_EQ(events.polls, 1U);
}

// A callback that calls poll_once() gets FAILED and changes nothing: the
// outer call goes on, and the next call from outside works.
TEST_F(PosixTransportTest, PollOnceFromACallbackReturnsFailed) {
    PollStatus inner = PollStatus::IDLE;
    bool called = false;
    events.receive_hook = [&] {
        inner = transport.poll_once(0);
        called = true;
    };
    ConnectionId id;
    const auto peer = accept_peer(id);
    const std::vector<std::uint8_t> request = stream_bytes(0, 5);
    ASSERT_EQ(peer->try_send(request), 5);
    ASSERT_TRUE(pump_until(transport, [&] { return called; }));
    EXPECT_EQ(inner, PollStatus::FAILED);
    EXPECT_EQ(events.received, request);
    EXPECT_NE(transport.poll_once(0), PollStatus::FAILED);
}

// --- Descriptor shortage ----------------------------------------------------

// An open descriptor, a socket that is never connected, closed when it goes
// out of scope.
class SpareDescriptor {
   public:
    SpareDescriptor() : fd_(::socket(AF_UNIX, SOCK_STREAM, 0)) {}

    ~SpareDescriptor() { release(); }

    SpareDescriptor(const SpareDescriptor&) = delete;
    SpareDescriptor& operator=(const SpareDescriptor&) = delete;
    SpareDescriptor(SpareDescriptor&&) = delete;
    SpareDescriptor& operator=(SpareDescriptor&&) = delete;

    [[nodiscard]] int get() const noexcept { return fd_; }

    void release() noexcept {
        if (fd_ >= 0) {
            static_cast<void>(::close(fd_));
            fd_ = -1;
        }
    }

   private:
    int fd_;
};

// Lowers the soft descriptor limit and restores it when it goes out of scope.
class DescriptorLimit {
   public:
    explicit DescriptorLimit(rlim_t limit) {
        if (getrlimit(RLIMIT_NOFILE, &saved_) == 0) {
            rlimit lowered = saved_;
            lowered.rlim_cur = limit;
            lowered_ = setrlimit(RLIMIT_NOFILE, &lowered) == 0;
        }
    }

    ~DescriptorLimit() { restore(); }

    // Put the limit back, which makes descriptors available again.
    void restore() noexcept {
        if (lowered_) {
            static_cast<void>(setrlimit(RLIMIT_NOFILE, &saved_));
            lowered_ = false;
        }
    }

    DescriptorLimit(const DescriptorLimit&) = delete;
    DescriptorLimit& operator=(const DescriptorLimit&) = delete;
    DescriptorLimit(DescriptorLimit&&) = delete;
    DescriptorLimit& operator=(DescriptorLimit&&) = delete;

    [[nodiscard]] bool lowered() const noexcept { return lowered_; }

   private:
    rlimit saved_{};
    bool lowered_ = false;
};

// accept4() fails with EMFILE and leaves the connection queued, which keeps
// the listener readable. poll_once() must still wait out its timeout, and
// must accept the connection once a descriptor is available again.
TEST_F(PosixTransportTest, PollOnceWaitsOutADescriptorShortageThenAccepts) {
    // A sanitiser runtime opens descriptors of its own the first time it
    // checks a call site, which the limit below would refuse. Every call or
    // member access on a polymorphic object under the limit goes through
    // `poll` or `accepted`, which run once before it.
    const auto poll = [&](std::uint32_t timeout_ms) {
        return transport.poll_once(timeout_ms);
    };
    const auto accepted = [&] { return events.connects.size(); };
    poll(0);
    ASSERT_EQ(accepted(), 0U);
    const Peer peer(transport.bound_port());  // queued, not yet accepted
    ASSERT_TRUE(peer.connected());

    // The first descriptor the process opens next is the lowest free number.
    // A limit equal to it leaves no descriptor free.
    SpareDescriptor probe;
    ASSERT_GE(probe.get(), 0);
    DescriptorLimit limit(static_cast<rlim_t>(probe.get()));
    ASSERT_TRUE(limit.lowered());
    probe.release();

    poll(0);  // finds the shortage
    EXPECT_EQ(accepted(), 0U);

    constexpr std::uint32_t WAIT_MS = 300;
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(poll(WAIT_MS), PollStatus::IDLE);
    EXPECT_GE(std::chrono::steady_clock::now() - start,
              std::chrono::milliseconds(WAIT_MS - 50))
        << "poll_once() returned early on the queued connection";
    EXPECT_EQ(accepted(), 0U);

    limit.restore();
    EXPECT_TRUE(pump_until(transport, [&] { return accepted() == 1; }));
}

// --- Allocation -------------------------------------------------------------

// Counts events without storing them, so the test can watch for allocation.
class CountingSink final : public ITransportEvents {
   public:
    explicit CountingSink(PosixTransport& owner) : transport(owner) {}

    void on_connect(ConnectionId client) override {
        id = client;
        ++connects;
    }

    void on_disconnect(ConnectionId /*client*/,
                       DisconnectReason /*reason*/) override {
        ++disconnects;
    }

    // Echoes what arrives and consumes it.
    void on_receive(ConnectionId client,
                    std::span<const std::uint8_t> data) override {
        received += data.size();
        echoed += transport.send(client, data);
        transport.consume(client, data.size());
    }

    void on_poll() override { ++polls; }

    PosixTransport& transport;
    ConnectionId id;
    std::size_t connects = 0;
    std::size_t disconnects = 0;
    std::size_t received = 0;
    std::size_t echoed = 0;
    std::size_t polls = 0;
};

// emb_http:AR-1: once listening, accepting, receiving, sending, arming
// timeouts, signalling and tearing down leave no net heap growth. The check is
// the specification's own, a net-heap watermark: an allocation that is freed
// before the end of the test is invisible to it. A sanitiser replaces the
// allocator the watermark reads, so the test skips there.
TEST(PosixTransportAllocationTest, SteadyStateLeavesNoNetHeapGrowth) {
    if (!emb_util::HeapWatermark::measuring()) {
        GTEST_SKIP() << "the allocator is not readable in this build";
    }
    PosixTransport transport;
    CountingSink sink(transport);
    transport.set_event_sink(&sink);
    ASSERT_TRUE(transport.listen(0));
    Peer peer(transport.bound_port());
    ASSERT_TRUE(peer.connected());

    std::array<std::uint8_t, 64> out{};
    std::array<std::uint8_t, 64> in{};
    out.fill(0x7E);
    constexpr int ROUNDS = 2000;
    emb_util::HeapWatermark heap;
    heap.arm();

    for (int i = 0; i < ROUNDS && sink.connects == 0; ++i) {
        transport.poll_once(5);
    }
    ASSERT_EQ(sink.connects, 1U);
    ASSERT_EQ(peer.try_send(out), static_cast<ssize_t>(out.size()));
    std::size_t echoed_back = 0;
    for (int i = 0; i < ROUNDS && echoed_back < out.size(); ++i) {
        transport.poll_once(5);
        const ssize_t count = peer.try_recv(in);
        echoed_back += count > 0 ? static_cast<std::size_t>(count) : 0U;
    }
    EXPECT_EQ(echoed_back, out.size());

    transport.arm_timeout(sink.id, TimeoutKind::IDLE, 100000);
    transport.clear_timeout(sink.id);
    EXPECT_EQ(transport.send_credit(sink.id), TX_RING_CAPACITY);
    transport.signal_completion();
    transport.poll_once(0);
    EXPECT_EQ(sink.polls, 1U);
    // Growth while the connection is live, then after its teardown.
    EXPECT_EQ(heap.growth_bytes(), 0U);

    transport.close_client(sink.id);
    for (int i = 0; i < ROUNDS && sink.disconnects == 0; ++i) {
        transport.poll_once(5);
        if (peer.try_recv(in) == 0) {
            peer.close();  // the FIN arrived: the peer's close ends the drain
        }
    }
    EXPECT_EQ(sink.disconnects, 1U);
    EXPECT_EQ(heap.growth_bytes(), 0U);
    EXPECT_EQ(sink.received, out.size());
    EXPECT_EQ(sink.echoed, out.size());
}

}  // namespace
