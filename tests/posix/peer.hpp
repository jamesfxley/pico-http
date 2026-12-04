// SPDX-License-Identifier: MIT
#pragma once

#include <sys/types.h>

#include <cstdint>
#include <span>

/// \file peer.hpp
/// A blocking-connect, non-blocking-I/O TCP client for the loopback tests. It
/// is the far end of the connections PosixTransport accepts, so each test sees
/// the wire as a real peer does.

namespace pico_http::posix_test {

/// A client socket connected to 127.0.0.1. A buffer size of zero keeps the
/// system default.
class Peer {
   public:
    /// Connect to `port`. connected() reports whether it succeeded.
    explicit Peer(std::uint16_t port, int receive_buffer = 0,
                  int send_buffer = 0);
    ~Peer();

    Peer(const Peer&) = delete;
    Peer& operator=(const Peer&) = delete;
    Peer(Peer&&) = delete;
    Peer& operator=(Peer&&) = delete;

    [[nodiscard]] bool connected() const noexcept { return fd_ >= 0; }

    /// Send without blocking. Returns the bytes sent, or -1 with errno set.
    [[nodiscard]] ssize_t try_send(std::span<const std::uint8_t> data) const;
    /// Receive without blocking. Returns the bytes received, zero at the
    /// peer's FIN, or -1 with errno set.
    [[nodiscard]] ssize_t try_recv(std::span<std::uint8_t> buffer) const;

    /// Fetch and clear the socket's pending error (SO_ERROR): zero when none,
    /// as after an orderly close. A reset that arrives after the peer's FIN
    /// leaves one that try_recv() does not report, because the FIN already
    /// ended the stream.
    [[nodiscard]] int take_error() const;

    /// Send FIN and keep reading.
    void shutdown_write() const;
    /// Close with FIN.
    void close();
    /// Close with RST.
    void reset();

   private:
    int fd_ = -1;
};

}  // namespace pico_http::posix_test
