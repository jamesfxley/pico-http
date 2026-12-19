// SPDX-License-Identifier: MIT
#include "pico_http/tcp/lwip_raw/lwip_raw_transport.hpp"

#include <gtest/gtest.h>
#include <lwip/err.h>
#include <lwip/init.h>
#include <lwip/ip_addr.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <lwip/priv/tcp_priv.h>
#include <lwip/stats.h>
#include <lwip/sys.h>
#include <lwip/tcp.h>
#include <lwip/tcpbase.h>
#include <lwip/timeouts.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "emb_http/config/sizing.hpp"
#include "emb_http/tcp/connection_id.hpp"
#include "emb_http/tcp/tcp_transport.hpp"
#include "emb_util/bytes/as_bytes.hpp"
#include "lwipopts.h"
#include "pico_http/tcp/lwip_raw/lwip_platform.hpp"

/// \file lwip_raw_transport_test.cpp
/// LwipRawTransport over lwIP's loopback interface, with a fake platform and a
/// raw-API client in the same lwIP. The test owns time and loopback delivery,
/// so every case is deterministic. The device suite covers the Pico glue and
/// the CYW43 path; these cases cover the generic transport.
///
/// Requirement IDs refer to docs/technical-specification.md: emb_http:AR-3 lock
/// discipline, emb_http:AR-4 stale ids, emb_http:AR-5 backpressure,
/// AR-15 write sizing, AR-16 receive window, emb_http:AR-9 completion,
/// emb_http:BR-6 and emb_http:RR-3 refusal, emb_http:PR-2 receive timing,
/// emb_http:TR-1 to emb_http:TR-4 and emb_http:TR-6 deadlines, emb_http:TR-5
/// drain linger, emb_http:AR-7 clock wrap.

// The clock lwIP and the fake platform share. lwIP's NO_SYS port asks the
// application for it. Both functions are declared by lwIP's headers.
namespace {

std::uint32_t& test_clock_ms() {
    static std::uint32_t now = 0;
    return now;
}

}  // namespace

extern "C" std::uint32_t sys_now(void) { return test_clock_ms(); }

extern "C" unsigned int lwip_port_rand(void) {
    // A fixed generator keeps initial sequence numbers and ports repeatable.
    static unsigned int state = 12345U;
    state = state * 1103515245U + 12345U;
    return state >> 8U;
}

namespace {

using emb_http::DisconnectReason;
using emb_http::ITransportEvents;
using emb_http::TimeoutKind;
using emb_http::tcp::ConnectionId;
using pico_http::ILwipPlatform;
using pico_http::ILwipPlatformEvents;
using pico_http::LwipRawTransport;

constexpr std::uint16_t PORT = 8080;
// lwIP's slow and fast timers run every 250 ms and 500 ms.
constexpr std::uint32_t TIMER_STEP_MS = 250;
// TIME_WAIT lasts 2 * TCP_MSL, which lwipopts/lwipopts.h sets to 1 s. lwIP's
// slow timer checks it every TIMER_STEP_MS, so two steps of margin cover the
// check that finds it expired.
constexpr std::uint32_t TIME_WAIT_EXPIRY_MS =
    (2 * TCP_MSL) + (2 * TIMER_STEP_MS);
// Loopback delivery can need several rounds: an ACK queued by one delivery is
// delivered by the next.
constexpr int LOOPBACK_ROUNDS = 16;
// Timer steps a test waits for a full ring to reach the client.
constexpr int DELIVERY_STEPS = 64;
// The datagram size every IPv4 host must accept (RFC 791). Over loopback it
// gives the 536-byte MSS TCP assumes for a peer that sends no MSS option, at
// which a full ring needs more pbufs than lwipopts/lwipopts.h lets one
// connection queue.
constexpr std::uint16_t SMALL_LINK_MTU = 576;
// A loopback MTU giving a 100-byte MSS, after the 20-byte IPv4 and TCP
// headers. In the second test build each data segment also carries 32 option
// bytes (lwipopts/lwipopts.h), which leaves 68 bytes of payload, so a write
// sized for larger segments needs more pbufs than lwIP lets one connection
// queue.
constexpr std::uint16_t TINY_LINK_MTU = 140;

// Lowers the loopback MTU for one test, so both ends negotiate a small MSS,
// and restores it afterwards.
class SmallSegmentLink {
   public:
    explicit SmallSegmentLink(std::uint16_t mtu)
        : loopback_(netif_find("lo0")) {
        EXPECT_NE(loopback_, nullptr) << "no loopback interface";
        if (loopback_ != nullptr) {
            saved_mtu_ = loopback_->mtu;
            loopback_->mtu = mtu;
        }
    }

    SmallSegmentLink(const SmallSegmentLink&) = delete;
    SmallSegmentLink& operator=(const SmallSegmentLink&) = delete;
    SmallSegmentLink(SmallSegmentLink&&) = delete;
    SmallSegmentLink& operator=(SmallSegmentLink&&) = delete;

    ~SmallSegmentLink() {
        if (loopback_ != nullptr) {
            loopback_->mtu = saved_mtu_;
        }
    }

   private:
    netif* loopback_;
    std::uint16_t saved_mtu_ = 0;
};

// Time the fake platform charges for each now_us() reading in the receive
// tests. One reading interval is over the 1 ms budget in the first and under
// it in the second, where two intervals are over it.
constexpr std::uint32_t SLOW_CALLBACK_STEP_US = 1200;
constexpr std::uint32_t FIRST_SEND_STEP_US = 600;

// What the platform did, and the clocks it reports.
class FakePlatform final : public ILwipPlatform {
   public:
    void lock_stack() override {
        ++lock_depth_;
        ++lock_count_;
        max_lock_depth_ = std::max(max_lock_depth_, lock_depth_);
    }

    void unlock_stack() override {
        if (lock_depth_ == 0) {
            ++unbalanced_unlocks_;
            return;
        }
        --lock_depth_;
    }

    [[nodiscard]] std::uint32_t now_ms() const override {
        return test_clock_ms();
    }

    [[nodiscard]] std::uint32_t now_us() const override {
        us_ += us_step_;
        return us_;
    }

    void start_scheduling(ILwipPlatformEvents& events,
                          std::uint32_t scan_interval_ms) override {
        events_ = &events;
        scan_interval_ms_ = scan_interval_ms;
        ++start_count_;
        lock_depth_at_start_ = lock_depth_;
    }

    void stop_scheduling() override {
        events_ = nullptr;
        ++stop_count_;
    }

    void signal_completion() override { ++completion_signals_; }

    void lock_completions() override { ++completion_locks_; }

    void unlock_completions() override { ++completion_unlocks_; }

    // The test drives what a real platform would schedule.
    void run_timeout_scan() {
        if (events_ != nullptr) {
            events_->run_timeout_scan();
        }
    }

    void run_completions() {
        if (events_ != nullptr) {
            events_->run_completions();
        }
    }

    void set_us_step(std::uint32_t step) { us_step_ = step; }

    void reset_max_lock_depth() { max_lock_depth_ = lock_depth_; }

    [[nodiscard]] std::size_t lock_depth() const { return lock_depth_; }

    [[nodiscard]] std::size_t lock_count() const { return lock_count_; }

    [[nodiscard]] std::size_t max_lock_depth() const { return max_lock_depth_; }

    [[nodiscard]] std::size_t unbalanced_unlocks() const {
        return unbalanced_unlocks_;
    }

    [[nodiscard]] bool scheduling() const { return events_ != nullptr; }

    [[nodiscard]] std::uint32_t scan_interval_ms() const {
        return scan_interval_ms_;
    }

    [[nodiscard]] std::size_t start_count() const { return start_count_; }

    [[nodiscard]] std::size_t stop_count() const { return stop_count_; }

    [[nodiscard]] std::size_t lock_depth_at_start() const {
        return lock_depth_at_start_;
    }

    [[nodiscard]] std::size_t completion_signals() const {
        return completion_signals_;
    }

    [[nodiscard]] std::size_t completion_locks() const {
        return completion_locks_;
    }

    [[nodiscard]] std::size_t completion_unlocks() const {
        return completion_unlocks_;
    }

   private:
    std::size_t lock_depth_ = 0;
    std::size_t lock_count_ = 0;
    std::size_t max_lock_depth_ = 0;
    std::size_t unbalanced_unlocks_ = 0;
    std::size_t lock_depth_at_start_ = 0;
    ILwipPlatformEvents* events_ = nullptr;
    std::uint32_t scan_interval_ms_ = 0;
    std::size_t start_count_ = 0;
    std::size_t stop_count_ = 0;
    std::size_t completion_signals_ = 0;
    std::size_t completion_locks_ = 0;
    std::size_t completion_unlocks_ = 0;
    mutable std::uint32_t us_ = 0;
    std::uint32_t us_step_ = 0;
};

// What the transport reported.
class RecordingEvents final : public ITransportEvents {
   public:
    struct Disconnect {
        ConnectionId id;
        DisconnectReason reason;
    };

    void on_connect(ConnectionId client) override {
        connects.push_back(client);
    }

    void on_disconnect(ConnectionId client, DisconnectReason reason) override {
        disconnects.push_back({.id = client, .reason = reason});
    }

    void on_receive(ConnectionId client,
                    std::span<const std::uint8_t> data) override {
        received.append(data.begin(), data.end());
        if (on_receive_hook) {
            on_receive_hook(client);
        }
    }

    void on_writable(ConnectionId /*client*/, std::size_t sendable) override {
        writable_bytes += sendable;
    }

    void on_refused() override { ++refusals; }

    void on_poll() override { ++polls; }

    // Runs inside every on_receive, as an application that answers from its
    // receive callback does.
    std::function<void(ConnectionId)> on_receive_hook;
    std::vector<ConnectionId> connects;
    std::vector<Disconnect> disconnects;
    std::string received;
    std::size_t writable_bytes = 0;
    std::size_t refusals = 0;
    std::size_t polls = 0;
};

// A client connection in the same lwIP, over the loopback interface.
struct Client {
    tcp_pcb* pcb = nullptr;
    bool connected = false;
    bool peer_closed = false;
    bool failed = false;
    // A stalled reader: received bytes stay unconsumed, so the advertised
    // window closes.
    bool holds_window = false;
    std::string received;
};

err_t client_connected(void* arg, tcp_pcb* /*pcb*/, err_t /*err*/) {
    static_cast<Client*>(arg)->connected = true;
    return ERR_OK;
}

err_t client_recv(void* arg, tcp_pcb* pcb, pbuf* data, err_t /*err*/) {
    auto* client = static_cast<Client*>(arg);
    if (data == nullptr) {
        client->peer_closed = true;
        return ERR_OK;
    }
    for (const pbuf* chunk = data; chunk != nullptr; chunk = chunk->next) {
        client->received.append(static_cast<const char*>(chunk->payload),
                                chunk->len);
    }
    if (!client->holds_window) {
        tcp_recved(pcb, data->tot_len);
    }
    pbuf_free(data);
    return ERR_OK;
}

void client_error(void* arg, err_t /*err*/) {
    auto* client = static_cast<Client*>(arg);
    // lwIP has freed the pcb when it reports an error.
    client->pcb = nullptr;
    client->failed = true;
}

// Owns lwIP's state across the process: lwIP initialises once, so each test
// restores a quiet stack instead.
class LwipRawTransportTest : public ::testing::Test {
   protected:
    static void SetUpTestSuite() {
        if (!is_initialised) {
            lwip_init();
            is_initialised = true;
        }
    }

    void SetUp() override {
        transport_ = std::make_unique<LwipRawTransport>(platform_);
        transport_->set_event_sink(&events_);
    }

    void TearDown() override {
        EXPECT_EQ(platform().lock_depth(), 0U) << "a lock was left held";
        EXPECT_EQ(platform().unbalanced_unlocks(), 0U);
        for (const auto& client : clients_) {
            if (client->pcb != nullptr) {
                tcp_abort(client->pcb);
                client->pcb = nullptr;
            }
        }
        platform().reset_max_lock_depth();
        const std::size_t locks_before_destructor = platform().lock_count();
        transport_.reset();
        EXPECT_EQ(platform().lock_count() - locks_before_destructor, 1U)
            << "the destructor takes the stack lock once";
        EXPECT_EQ(platform().max_lock_depth(), 1U);
        EXPECT_EQ(platform().lock_depth(), 0U)
            << "the destructor left a lock held";
        EXPECT_EQ(platform().unbalanced_unlocks(), 0U);
        // Let connections in TIME_WAIT expire so the next test starts with a
        // full PCB pool.
        advance(TIME_WAIT_EXPIRY_MS);
        EXPECT_EQ(tcp_tw_pcbs, nullptr) << "TIME_WAIT_EXPIRY_MS is too short";
    }

    // Deliver everything queued on the loopback interface.
    static void settle() {
        for (int round = 0; round < LOOPBACK_ROUNDS; ++round) {
            netif_poll_all();
        }
    }

    // Move time forward in lwIP timer steps, running lwIP's timers and the
    // loopback queue after each.
    static void advance(std::uint32_t ms) {
        for (std::uint32_t elapsed = 0; elapsed < ms;
             elapsed += TIMER_STEP_MS) {
            test_clock_ms() += TIMER_STEP_MS;
            sys_check_timeouts();
            settle();
        }
    }

    Client& connect_client() {
        auto& client = clients_.emplace_back(std::make_unique<Client>());
        client->pcb = tcp_new();
        tcp_arg(client->pcb, client.get());
        tcp_recv(client->pcb, client_recv);
        tcp_err(client->pcb, client_error);
        tcp_nagle_disable(client->pcb);
        ip_addr_t address;
        ip_addr_set_loopback(0, &address);
        EXPECT_EQ(tcp_connect(client->pcb, &address, PORT, client_connected),
                  ERR_OK);
        settle();
        return *client;
    }

    // A listening transport with one connected client.
    Client& listen_and_connect() {
        EXPECT_TRUE(transport().listen(PORT));
        return connect_client();
    }

    static void client_send(Client& client, std::string_view data) {
        ASSERT_NE(client.pcb, nullptr);
        ASSERT_EQ(tcp_write(client.pcb, data.data(),
                            static_cast<std::uint16_t>(data.size()),
                            TCP_WRITE_FLAG_COPY),
                  ERR_OK);
        ASSERT_EQ(tcp_output(client.pcb), ERR_OK);
        settle();
    }

    // AR-15: sends a full ring to the first connection's client and
    // requires every byte to arrive with no queue-length refusal in lwIP.
    void expect_ring_delivered(const Client& client) {
        ASSERT_EQ(events().connects.size(), 1U);
        const ConnectionId id = events().connects.front();
        const std::string payload(emb_http::TX_RING_CAPACITY, 'z');
        const auto refusals_before = lwip_stats.tcp.memerr;

        ASSERT_EQ(transport().send(id, bytes(payload)), payload.size());
        for (int step = 0;
             step < DELIVERY_STEPS && client.received.size() < payload.size();
             ++step) {
            advance(TIMER_STEP_MS);
        }

        ASSERT_EQ(client.received.size(), payload.size());
        EXPECT_EQ(client.received, payload);
        EXPECT_EQ(lwip_stats.tcp.memerr, refusals_before);
    }

    // AR-15: offers sends to a client that stops reading, so lwIP's
    // send queue fills, then lets it read again. Requires no queue-length
    // refusal in lwIP and every accepted byte to arrive.
    void expect_stalled_reader_resumes(Client& client) {
        ASSERT_EQ(events().connects.size(), 1U);
        const ConnectionId id = events().connects.front();
        const std::string payload(emb_http::TX_RING_CAPACITY, 'z');
        client.holds_window = true;
        const auto refusals_before = lwip_stats.tcp.memerr;

        std::string accepted;
        for (int step = 0; step < DELIVERY_STEPS; ++step) {
            const std::size_t taken = transport().send(id, bytes(payload));
            accepted.append(payload, 0, taken);
            advance(TIMER_STEP_MS);
        }
        EXPECT_EQ(lwip_stats.tcp.memerr, refusals_before);

        client.holds_window = false;
        ASSERT_NE(client.pcb, nullptr);
        tcp_recved(client.pcb,
                   static_cast<std::uint16_t>(client.received.size()));
        for (int step = 0;
             step < DELIVERY_STEPS && client.received.size() < accepted.size();
             ++step) {
            advance(TIMER_STEP_MS);
        }
        ASSERT_EQ(client.received.size(), accepted.size());
        EXPECT_EQ(client.received, accepted);
        EXPECT_EQ(lwip_stats.tcp.memerr, refusals_before);
    }

    // Runs an operation and requires it to take the stack lock exactly once,
    // not nested inside another hold, and to leave it released. ILwipPlatform
    // allows nesting; this pins the single-lock behaviour the transport has.
    template <typename Operation>
    void expect_one_stack_lock(std::string_view name, Operation operation) {
        SCOPED_TRACE(std::string(name));
        platform().reset_max_lock_depth();
        const std::size_t locks_before = platform().lock_count();

        operation();

        EXPECT_EQ(platform().lock_count() - locks_before, 1U);
        EXPECT_EQ(platform().max_lock_depth(), 1U);
        EXPECT_EQ(platform().lock_depth(), 0U);
    }

    static std::span<const std::uint8_t> bytes(std::string_view text) {
        return emb_util::as_bytes(text);
    }

    [[nodiscard]] FakePlatform& platform() { return platform_; }

    [[nodiscard]] RecordingEvents& events() { return events_; }

    [[nodiscard]] LwipRawTransport& transport() { return *transport_; }

   private:
    static inline bool is_initialised = false;
    FakePlatform platform_;
    RecordingEvents events_;
    std::unique_ptr<LwipRawTransport> transport_;
    std::vector<std::unique_ptr<Client>> clients_;
};

// emb_http:AR-3, emb_http:AR-9: listening takes the stack lock and asks the
// platform to run the 100 ms scan and the completions.
TEST_F(LwipRawTransportTest, ListenStartsSchedulingUnderTheStackLock) {
    ASSERT_TRUE(transport().listen(PORT));

    EXPECT_EQ(platform().start_count(), 1U);
    EXPECT_TRUE(platform().scheduling());
    EXPECT_EQ(platform().scan_interval_ms(), 100U);
    EXPECT_GE(platform().lock_depth_at_start(), 1U);
    EXPECT_EQ(platform().lock_depth(), 0U);
}

// An accepted connection takes a slot and carries a valid id.
TEST_F(LwipRawTransportTest, AcceptsAClientIntoASlot) {
    const Client& client = listen_and_connect();

    EXPECT_TRUE(client.connected);
    ASSERT_EQ(events().connects.size(), 1U);
    EXPECT_TRUE(events().connects.front().valid());
    EXPECT_TRUE(transport().is_open(events().connects.front()));
    EXPECT_EQ(events().refusals, 0U);
}

// Received bytes reach the sink in order.
TEST_F(LwipRawTransportTest, DeliversReceivedBytesInOrder) {
    Client& client = listen_and_connect();

    client_send(client, "GET / HTTP/1.1\r\n");
    client_send(client, "Host: pico\r\n\r\n");

    EXPECT_EQ(events().received, "GET / HTTP/1.1\r\nHost: pico\r\n\r\n");
}

// emb_http:PR-2: every receive callback is timed, in every build type.
TEST_F(LwipRawTransportTest, TimesEveryReceiveCallback) {
    Client& client = listen_and_connect();
    LwipRawTransport::reset_receive_stats();

    client_send(client, "x");
    client_send(client, "y");
    const LwipRawTransport::ReceiveStats stats =
        LwipRawTransport::receive_stats();

    EXPECT_EQ(stats.samples, 2U);
    EXPECT_EQ(stats.within_1ms, 2U);
    EXPECT_EQ(stats.total_within_1ms, 2U);
}

// emb_http:PR-2: a receive callback slower than 1 ms is sampled but not counted
// within the 1 ms budget, and its duration is recorded as the maximum. The
// platform's microsecond clock advances by SLOW_CALLBACK_STEP_US at each
// reading, and a callback that does not send reads it at its start and its end.
TEST_F(LwipRawTransportTest, ASlowReceiveCallbackIsOutsideTheBudget) {
    Client& client = listen_and_connect();
    LwipRawTransport::reset_receive_stats();
    platform().set_us_step(SLOW_CALLBACK_STEP_US);

    client_send(client, "x");
    const LwipRawTransport::ReceiveStats stats =
        LwipRawTransport::receive_stats();

    EXPECT_EQ(stats.samples, 1U);
    EXPECT_EQ(stats.within_1ms, 0U);
    EXPECT_EQ(stats.total_within_1ms, 0U);
    EXPECT_EQ(stats.max_us, SLOW_CALLBACK_STEP_US);
    EXPECT_EQ(stats.total_max_us, SLOW_CALLBACK_STEP_US);
}

// emb_http:PR-2: processing ends at the callback's first send. A callback that
// sends then keeps running is within the budget by its processing time and
// outside it by its total time: the callback reads the clock at its start, at
// its first send and at its return. A second send in the same callback does not
// move the end point.
TEST_F(LwipRawTransportTest, ProcessingEndsAtTheFirstSend) {
    Client& client = listen_and_connect();
    events().on_receive_hook = [this](ConnectionId id) {
        EXPECT_EQ(transport().send(id, bytes("a")), 1U);
        EXPECT_EQ(transport().send(id, bytes("b")), 1U);
    };
    LwipRawTransport::reset_receive_stats();
    platform().set_us_step(FIRST_SEND_STEP_US);

    client_send(client, "x");
    const LwipRawTransport::ReceiveStats stats =
        LwipRawTransport::receive_stats();

    EXPECT_EQ(stats.samples, 1U);
    EXPECT_EQ(stats.within_1ms, 1U) << "processing ended at the first send";
    EXPECT_EQ(stats.max_us, FIRST_SEND_STEP_US);
    EXPECT_EQ(stats.total_within_1ms, 0U);
    EXPECT_GT(stats.total_max_us, stats.max_us)
        << "the total runs to the callback's return";
}

// AR-16: the receive window stays closed until the application consumes
// the bytes it was given.
TEST_F(LwipRawTransportTest, ReceiveWindowReopensOnlyOnConsume) {
    Client& client = listen_and_connect();
    ASSERT_EQ(events().connects.size(), 1U);
    const ConnectionId id = events().connects.front();

    client_send(client, std::string(emb_http::ADVERTISED_RX_WINDOW, 'a'));
    ASSERT_EQ(events().received.size(), emb_http::ADVERTISED_RX_WINDOW);
    advance(TIMER_STEP_MS);
    EXPECT_EQ(client.pcb->snd_wnd, 0U) << "delivered but unconsumed bytes "
                                          "must keep the window closed";

    transport().consume(id, emb_http::ADVERTISED_RX_WINDOW);
    advance(TIMER_STEP_MS);

    EXPECT_EQ(client.pcb->snd_wnd, emb_http::ADVERTISED_RX_WINDOW);
}

// emb_http:AR-5: send() stages bytes in the ring and lwIP transmits them, and
// the acknowledgement returns the ring space and reports it.
TEST_F(LwipRawTransportTest, SendFlushesToThePeerAndReportsWritable) {
    const Client& client = listen_and_connect();
    ASSERT_EQ(events().connects.size(), 1U);
    const ConnectionId id = events().connects.front();
    constexpr std::string_view RESPONSE = "HTTP/1.1 200 OK\r\n\r\n";

    EXPECT_EQ(transport().send_credit(id), emb_http::TX_RING_CAPACITY);
    EXPECT_EQ(transport().send(id, bytes(RESPONSE)), RESPONSE.size());
    settle();
    EXPECT_EQ(client.received, RESPONSE);

    // The peer's delayed ACK returns the ring space and reports it.
    advance(TIMER_STEP_MS);
    EXPECT_EQ(events().writable_bytes, RESPONSE.size());
    EXPECT_EQ(transport().send_credit(id), emb_http::TX_RING_CAPACITY);
}

// emb_http:AR-5: a send larger than lwIP's buffer is flushed as
// acknowledgements free room, so nothing is dropped for want of room.
TEST_F(LwipRawTransportTest, SendCarriesMoreThanTheSendBufferAcrossAcks) {
    const Client& client = listen_and_connect();
    ASSERT_EQ(events().connects.size(), 1U);
    const ConnectionId id = events().connects.front();
    const std::string payload(emb_http::TX_RING_CAPACITY, 'z');

    ASSERT_EQ(transport().send(id, bytes(payload)), payload.size());
    for (int step = 0; step < 16 && client.received.size() < payload.size();
         ++step) {
        advance(TIMER_STEP_MS);
    }

    EXPECT_EQ(client.received, payload);
}

// AR-15: on a link whose MSS splits the ring into more segments than
// lwIP's send queue holds, each write still fits the queue, so a response
// larger than the queue flows instead of being refused on every retry.
TEST_F(LwipRawTransportTest, ASmallSegmentLinkCarriesAFullRing) {
    const SmallSegmentLink link(SMALL_LINK_MTU);
    const Client& client = listen_and_connect();

    expect_ring_delivered(client);
}

// AR-15: each write fits the queue at the payload lwIP's segments
// actually hold. In the second test build the timestamp and hook options take
// 32 of each segment's 100 bytes.
TEST_F(LwipRawTransportTest, ATinySegmentLinkCarriesAFullRing) {
    const SmallSegmentLink link(TINY_LINK_MTU);
    const Client& client = listen_and_connect();

    expect_ring_delivered(client);
}

// lwIP 2.2.1's persist timer splits a queued segment without the
// option-length hook's bytes (tcp_split_unsent_seg, tcp_out.c:876), so with
// the hook defined a stalled reader corrupts the split segment inside lwIP.
#ifndef LWIP_HOOK_TCP_OUT_TCPOPT_LENGTH
// AR-15: a stalled reader leaves lwIP's send queue full. The transport
// waits for room instead of offering writes lwIP must refuse, so lwIP's
// allocation failure counter stays a count of allocation failures, and the
// bytes flow once the reader resumes.
TEST_F(LwipRawTransportTest, AStalledReaderDrawsNoQueueRefusals) {
    const SmallSegmentLink link(SMALL_LINK_MTU);
    Client& client = listen_and_connect();

    expect_stalled_reader_resumes(client);
}

// AR-15: a stalled reader on the tiny-segment link draws no queue
// refusal, and every accepted byte arrives once it resumes.
TEST_F(LwipRawTransportTest, ATinySegmentLinkResumesAStalledReader) {
    const SmallSegmentLink link(TINY_LINK_MTU);
    Client& client = listen_and_connect();

    expect_stalled_reader_resumes(client);
}
#endif  // LWIP_HOOK_TCP_OUT_TCPOPT_LENGTH

// emb_http:AR-4: the peer closing ends the connection and invalidates its id.
TEST_F(LwipRawTransportTest, PeerCloseReleasesTheSlot) {
    Client& client = listen_and_connect();
    ASSERT_EQ(events().connects.size(), 1U);
    const ConnectionId id = events().connects.front();

    ASSERT_EQ(tcp_close(client.pcb), ERR_OK);
    client.pcb = nullptr;
    settle();

    ASSERT_EQ(events().disconnects.size(), 1U);
    EXPECT_EQ(events().disconnects.front().id, id);
    EXPECT_EQ(events().disconnects.front().reason,
              DisconnectReason::PEER_CLOSED);
    EXPECT_FALSE(transport().is_open(id));
    EXPECT_EQ(transport().send(id, bytes("late")), 0U);
}

// emb_http:AR-4: a slot a closed connection frees is reused with a new id, and
// the old id stays inert.
TEST_F(LwipRawTransportTest, ASlotIsReusedWithADifferentId) {
    Client& first = listen_and_connect();
    ASSERT_EQ(events().connects.size(), 1U);
    const ConnectionId first_id = events().connects.front();
    ASSERT_EQ(tcp_close(first.pcb), ERR_OK);
    first.pcb = nullptr;
    settle();

    connect_client();

    ASSERT_EQ(events().connects.size(), 2U);
    EXPECT_EQ(events().connects.back().slot(), first_id.slot());
    EXPECT_NE(events().connects.back(), first_id);
    EXPECT_FALSE(transport().is_open(first_id));
    EXPECT_EQ(transport().send(first_id, bytes("late")), 0U);
}

// emb_http:AR-4: a transport-initiated close with nothing queued is immediate,
// and its id goes stale.
TEST_F(LwipRawTransportTest, LocalCloseSendsFinAndReportsServerClosed) {
    const Client& client = listen_and_connect();
    ASSERT_EQ(events().connects.size(), 1U);
    const ConnectionId id = events().connects.front();

    transport().close_client(id);
    settle();

    EXPECT_TRUE(client.peer_closed);
    ASSERT_EQ(events().disconnects.size(), 1U);
    EXPECT_EQ(events().disconnects.front().reason,
              DisconnectReason::SERVER_CLOSED);
    EXPECT_FALSE(transport().is_open(id));
    EXPECT_EQ(transport().send(id, bytes("late")), 0U);
}

// emb_http:TR-5: a close with queued bytes waits for the peer to acknowledge
// them, so the response is not cut off.
TEST_F(LwipRawTransportTest, LocalCloseDrainsQueuedBytesBeforeClosing) {
    const Client& client = listen_and_connect();
    ASSERT_EQ(events().connects.size(), 1U);
    const ConnectionId id = events().connects.front();
    constexpr std::string_view RESPONSE = "goodbye";
    ASSERT_EQ(transport().send(id, bytes(RESPONSE)), RESPONSE.size());

    transport().close_client(id);
    EXPECT_TRUE(events().disconnects.empty()) << "the peer has not acked yet";
    EXPECT_EQ(transport().send(id, bytes("more")), 0U);
    settle();
    advance(TIMER_STEP_MS);

    EXPECT_EQ(client.received, RESPONSE);
    EXPECT_TRUE(client.peer_closed);
    ASSERT_EQ(events().disconnects.size(), 1U);
    EXPECT_EQ(events().disconnects.front().reason,
              DisconnectReason::SERVER_CLOSED);
}

// emb_http:TR-5: a peer that never acknowledges is cut off when the drain
// linger expires. The cut is an abort, so the peer sees a reset and no FIN:
// lwIP can still hold pointers into the NOCOPY transmit ring, and a graceful
// close would keep them live after the ring is cleared.
TEST_F(LwipRawTransportTest, DrainLingerExpiryAbortsAStalledClose) {
    const Client& client = listen_and_connect();
    ASSERT_EQ(events().connects.size(), 1U);
    const ConnectionId id = events().connects.front();
    ASSERT_EQ(transport().send(id, bytes("unacked")), 7U);

    // Loopback delivery is not run, so the peer never acknowledges.
    transport().close_client(id);
    test_clock_ms() += emb_http::DRAIN_LINGER_MS - 1;
    platform().run_timeout_scan();
    EXPECT_TRUE(events().disconnects.empty());
    test_clock_ms() += 1;
    platform().run_timeout_scan();

    ASSERT_EQ(events().disconnects.size(), 1U);
    EXPECT_EQ(events().disconnects.front().reason,
              DisconnectReason::TIMEOUT_DRAIN);
    EXPECT_FALSE(transport().is_open(id));
    settle();
    EXPECT_TRUE(client.failed) << "tcp_abort sends a reset";
    EXPECT_FALSE(client.peer_closed) << "tcp_close would have sent a FIN";
}

// emb_http:TR-1: the periodic scan expires an armed deadline, and only then.
TEST_F(LwipRawTransportTest, TimeoutScanClosesAConnectionAtItsDeadline) {
    const Client& client = listen_and_connect();
    ASSERT_EQ(events().connects.size(), 1U);
    const ConnectionId id = events().connects.front();
    constexpr std::uint32_t HEADER_MS = 5000;
    transport().arm_timeout(id, TimeoutKind::HEADER, HEADER_MS);

    test_clock_ms() += HEADER_MS - 1;
    platform().run_timeout_scan();
    EXPECT_TRUE(events().disconnects.empty());
    EXPECT_TRUE(transport().is_open(id));

    test_clock_ms() += 1;
    platform().run_timeout_scan();

    ASSERT_EQ(events().disconnects.size(), 1U);
    EXPECT_EQ(events().disconnects.front().reason,
              DisconnectReason::TIMEOUT_HEADER);
    EXPECT_FALSE(transport().is_open(id));
    // With nothing queued, the close is graceful: the peer sees a FIN.
    settle();
    EXPECT_TRUE(client.peer_closed);
}

// emb_http:TR-1: a cleared deadline does not fire.
TEST_F(LwipRawTransportTest, ClearedTimeoutDoesNotFire) {
    listen_and_connect();
    ASSERT_EQ(events().connects.size(), 1U);
    const ConnectionId id = events().connects.front();
    transport().arm_timeout(id, TimeoutKind::HEADER, 100);
    transport().clear_timeout(id);

    test_clock_ms() += 1000;
    platform().run_timeout_scan();

    EXPECT_TRUE(events().disconnects.empty());
    EXPECT_TRUE(transport().is_open(id));
}

// emb_http:TR-1, emb_http:TR-2, emb_http:TR-3, emb_http:TR-4, emb_http:TR-6:
// a deadline of each kind fires at its time, not before, and reports the reason
// of its kind.
TEST_F(LwipRawTransportTest, EachTimeoutKindClosesWithItsReason) {
    struct Case {
        TimeoutKind kind;
        DisconnectReason reason;
    };

    constexpr std::array<Case, 5> CASES{{
        {.kind = TimeoutKind::HEADER,
         .reason = DisconnectReason::TIMEOUT_HEADER},
        {.kind = TimeoutKind::BODY, .reason = DisconnectReason::TIMEOUT_BODY},
        {.kind = TimeoutKind::IDLE, .reason = DisconnectReason::TIMEOUT_IDLE},
        {.kind = TimeoutKind::WRITE, .reason = DisconnectReason::TIMEOUT_WRITE},
        {.kind = TimeoutKind::HANDLER,
         .reason = DisconnectReason::TIMEOUT_HANDLER},
    }};
    constexpr std::uint32_t DEADLINE_MS = 100;
    ASSERT_TRUE(transport().listen(PORT));
    for (const Case& test_case : CASES) {
        SCOPED_TRACE(static_cast<int>(test_case.kind));
        const std::size_t connects_before = events().connects.size();
        const std::size_t disconnects_before = events().disconnects.size();
        connect_client();
        ASSERT_EQ(events().connects.size(), connects_before + 1);
        const ConnectionId id = events().connects.back();
        transport().arm_timeout(id, test_case.kind, DEADLINE_MS);

        test_clock_ms() += DEADLINE_MS - 1;
        platform().run_timeout_scan();
        EXPECT_TRUE(transport().is_open(id)) << "fired early";

        test_clock_ms() += 1;
        platform().run_timeout_scan();
        EXPECT_FALSE(transport().is_open(id));
        ASSERT_EQ(events().disconnects.size(), disconnects_before + 1);
        EXPECT_EQ(events().disconnects.back().reason, test_case.reason);
        settle();
    }
}

// emb_http:AR-7: a deadline on the far side of the 32-bit clock wrap fires at
// its time and not before.
TEST_F(LwipRawTransportTest, ADeadlineHoldsAcrossTheClockWrap) {
    listen_and_connect();
    ASSERT_EQ(events().connects.size(), 1U);
    const ConnectionId id = events().connects.front();
    constexpr std::uint32_t DEADLINE_MS = 100;
    test_clock_ms() = UINT32_MAX - (DEADLINE_MS / 2);
    // lwIP's own timers share the clock, so they move with it.
    sys_restart_timeouts();
    transport().arm_timeout(id, TimeoutKind::IDLE, DEADLINE_MS);

    platform().run_timeout_scan();
    EXPECT_TRUE(transport().is_open(id)) << "fired before the wrap";
    test_clock_ms() += DEADLINE_MS - 1;
    ASSERT_LT(test_clock_ms(), DEADLINE_MS) << "the clock did not wrap";
    platform().run_timeout_scan();
    EXPECT_TRUE(transport().is_open(id)) << "fired early";

    test_clock_ms() += 1;
    platform().run_timeout_scan();
    EXPECT_FALSE(transport().is_open(id));
    ASSERT_EQ(events().disconnects.size(), 1U);
    EXPECT_EQ(events().disconnects.front().reason,
              DisconnectReason::TIMEOUT_IDLE);
}

// emb_http:BR-6, emb_http:RR-3: with every slot taken, the next connection is
// refused at the TCP layer and reported through on_refused().
TEST_F(LwipRawTransportTest, RefusesAConnectionWhenEverySlotIsTaken) {
    ASSERT_TRUE(transport().listen(PORT));
    for (std::size_t index = 0; index < emb_http::MAX_CONNECTIONS; ++index) {
        connect_client();
    }
    ASSERT_EQ(events().connects.size(), emb_http::MAX_CONNECTIONS);
    ASSERT_EQ(events().refusals, 0U);

    const Client& extra = connect_client();

    EXPECT_EQ(events().refusals, 1U);
    EXPECT_EQ(events().connects.size(), emb_http::MAX_CONNECTIONS);
    EXPECT_TRUE(extra.failed);
}

// emb_http:AR-4: closing the server ends every connection with the same reason
// and stops the platform's scheduling.
TEST_F(LwipRawTransportTest, CloseServerEndsEveryConnection) {
    listen_and_connect();
    connect_client();
    ASSERT_EQ(events().connects.size(), 2U);

    transport().close_server();
    settle();

    ASSERT_EQ(events().disconnects.size(), 2U);
    for (const auto& disconnect : events().disconnects) {
        EXPECT_EQ(disconnect.reason, DisconnectReason::SERVER_CLOSED);
        EXPECT_FALSE(transport().is_open(disconnect.id));
        EXPECT_EQ(transport().send(disconnect.id, bytes("late")), 0U);
    }
    EXPECT_EQ(platform().stop_count(), 1U);
    EXPECT_FALSE(platform().scheduling());
}

// emb_http:AR-9: the transport forwards completion signals and the completion
// lock to the platform, and the platform's run_completions() reaches the sink.
TEST_F(LwipRawTransportTest, CompletionsGoThroughThePlatform) {
    ASSERT_TRUE(transport().listen(PORT));

    transport().signal_completion();
    transport().lock_completions();
    transport().unlock_completions();
    platform().run_completions();

    EXPECT_EQ(platform().completion_signals(), 1U);
    EXPECT_EQ(platform().completion_locks(), 1U);
    EXPECT_EQ(platform().completion_unlocks(), 1U);
    EXPECT_EQ(events().polls, 1U);
}

// emb_http:AR-3: each public operation that touches lwIP takes the stack lock
// exactly once at top level and releases it. The destructor is checked in
// TearDown().
TEST_F(LwipRawTransportTest, EveryOperationHoldsTheStackLockOnce) {
    expect_one_stack_lock("listen",
                          [this] { EXPECT_TRUE(transport().listen(PORT)); });
    connect_client();
    ASSERT_EQ(events().connects.size(), 1U);
    const ConnectionId id = events().connects.front();

    expect_one_stack_lock(
        "send", [&] { EXPECT_EQ(transport().send(id, bytes("a")), 1U); });
    expect_one_stack_lock("send_credit",
                          [&] { EXPECT_GT(transport().send_credit(id), 0U); });
    expect_one_stack_lock("consume", [&] { transport().consume(id, 0); });
    expect_one_stack_lock("close_client",
                          [&] { transport().close_client(id); });
    expect_one_stack_lock("close_server",
                          [this] { transport().close_server(); });
}

#ifndef NDEBUG
// Time the fake platform charges for each now_us() call in the slow hold.
constexpr std::uint32_t SLOW_HOLD_US = 600;

// emb_http:AR-3: the sampler counts a hold over 500 us as outside the budget.
TEST_F(LwipRawTransportTest, LockHoldSamplerSeparatesSlowHolds) {
    LwipRawTransport::reset_lock_hold_stats();
    ASSERT_TRUE(transport().listen(PORT));
    const LwipRawTransport::LockHoldStats fast =
        LwipRawTransport::lock_hold_stats();
    EXPECT_EQ(fast.samples, 1U);
    EXPECT_EQ(fast.within_500us, 1U);

    platform().set_us_step(SLOW_HOLD_US);
    transport().consume(ConnectionId{}, 0);
    const LwipRawTransport::LockHoldStats slow =
        LwipRawTransport::lock_hold_stats();

    EXPECT_EQ(slow.samples, 2U);
    EXPECT_EQ(slow.within_500us, 1U);
    EXPECT_EQ(slow.max_us, SLOW_HOLD_US);
}
#endif

}  // namespace
