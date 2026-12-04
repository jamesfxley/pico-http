// SPDX-License-Identifier: MIT
#include "peer.hpp"

#include <asm-generic/socket.h>  // where include-cleaner finds SOL_SOCKET, SO_*
#include <netdb.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <memory>
#include <span>

namespace pico_http::posix_test {

namespace {

constexpr int NON_BLOCKING_FLAGS = static_cast<int>(
    static_cast<unsigned>(MSG_DONTWAIT) | static_cast<unsigned>(MSG_NOSIGNAL));

struct AddrInfoDeleter {
    void operator()(addrinfo* info) const noexcept { ::freeaddrinfo(info); }
};

void set_buffer(int fd, int name, int bytes) {
    if (bytes > 0) {
        static_cast<void>(
            ::setsockopt(fd, SOL_SOCKET, name, &bytes, sizeof bytes));
    }
}

}  // namespace

Peer::Peer(std::uint16_t port, int receive_buffer, int send_buffer) {
    std::array<char, 8> service{};
    const auto converted = std::to_chars(
        service.data(), service.data() + service.size() - 1, port);
    *converted.ptr = '\0';
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = static_cast<int>(static_cast<unsigned>(AI_NUMERICHOST) |
                                      static_cast<unsigned>(AI_NUMERICSERV));
    addrinfo* raw = nullptr;
    if (::getaddrinfo("127.0.0.1", service.data(), &hints, &raw) != 0) {
        return;
    }
    const std::unique_ptr<addrinfo, AddrInfoDeleter> info(raw);
    const int fd = ::socket(info->ai_family, info->ai_socktype, 0);
    if (fd < 0) {
        return;
    }
    // Buffer sizes are set before connect so they shape the window.
    set_buffer(fd, SO_RCVBUF, receive_buffer);
    set_buffer(fd, SO_SNDBUF, send_buffer);
    if (::connect(fd, info->ai_addr, info->ai_addrlen) != 0) {
        static_cast<void>(::close(fd));
        return;
    }
    fd_ = fd;
}

Peer::~Peer() { close(); }

ssize_t Peer::try_send(std::span<const std::uint8_t> data) const {
    return ::send(fd_, data.data(), data.size(), NON_BLOCKING_FLAGS);
}

ssize_t Peer::try_recv(std::span<std::uint8_t> buffer) const {
    return ::recv(fd_, buffer.data(), buffer.size(), MSG_DONTWAIT);
}

int Peer::take_error() const {
    int error = 0;
    socklen_t length = sizeof error;
    if (::getsockopt(fd_, SOL_SOCKET, SO_ERROR, &error, &length) != 0) {
        return errno;
    }
    return error;
}

void Peer::shutdown_write() const {
    static_cast<void>(::shutdown(fd_, SHUT_WR));
}

void Peer::close() {
    if (fd_ >= 0) {
        static_cast<void>(::close(fd_));
        fd_ = -1;
    }
}

void Peer::reset() {
    if (fd_ >= 0) {
        const linger abort_now{.l_onoff = 1, .l_linger = 0};
        static_cast<void>(::setsockopt(fd_, SOL_SOCKET, SO_LINGER, &abort_now,
                                       sizeof abort_now));
        close();
    }
}

}  // namespace pico_http::posix_test
