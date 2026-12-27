// Bazarish project (c) 2026
#pragma once

#include "TestUtil.hpp"

#include <array>
#include <cstddef>
#include <string_view>
#include <thread>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace testutil {

class DroppingSam {
public:
    DroppingSam()
        : listener_(::socket(AF_INET, SOCK_STREAM, 0))
    {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size = sizeof(address);
        CHECK(::bind(listener_, reinterpret_cast<sockaddr*>(&address), size) == 0);
        CHECK(::listen(listener_, SOMAXCONN) == 0);
        CHECK(::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &size) == 0);
        port = ntohs(address.sin_port);
        greeter_ = std::thread([this]() { greet(); });
    }
    ~DroppingSam()
    {
        ::shutdown(listener_, SHUT_RDWR);
        greeter_.join();
        ::close(listener_);
    }
    DroppingSam(const DroppingSam&) = delete;
    DroppingSam& operator=(const DroppingSam&) = delete;

    static constexpr char kHost[] = "127.0.0.1";
    int port = 0;

private:
    static constexpr std::size_t kCommandBytes = 4096;

    void greet()
    {
        constexpr std::string_view kGreeting = "HELLO REPLY RESULT=OK VERSION=3.3\n";
        for (int client = ::accept(listener_, nullptr, nullptr); client >= 0;
             client = ::accept(listener_, nullptr, nullptr)) {
            std::array<char, kCommandBytes> command{};
            if (::recv(client, command.data(), command.size(), 0) > 0
                && ::send(client, kGreeting.data(), kGreeting.size(), MSG_NOSIGNAL) > 0) {
                static_cast<void>(::recv(client, command.data(), command.size(), 0));
            }
            ::close(client);
        }
    }

    const int listener_;
    std::thread greeter_;
};

}  // namespace testutil
