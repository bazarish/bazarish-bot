// Bazarish project (c) 2026
#pragma once

#include <bazarish/I2p.hpp>

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace bazarish::bot {

// The admins' way in from outside: one destination of the host's own, streams relayed to a loopback listener.
class ManageFront {
public:
    ManageFront(i2p::Router& router, const std::filesystem::path& keysFile, i2p::Privacy privacy, int localPort);
    ~ManageFront();

    ManageFront(const ManageFront&) = delete;
    ManageFront& operator=(const ManageFront&) = delete;

    std::string address() const { return address_; }
    bool ready() const;
    void stop();

    static i2p::Keys keysAt(const std::filesystem::path& keysFile);

private:
    struct Relay {
        std::thread thread;
        std::shared_ptr<i2p::Stream> stream;
        int fd = -1;
        std::shared_ptr<std::atomic<bool>> finished;
    };

    void acceptLoop();
    std::size_t reapRelays(bool all);

    const int localPort_;
    std::shared_ptr<i2p::Endpoint> endpoint_;
    std::string address_;
    std::thread acceptThread_;
    std::atomic<bool> running_{true};
    std::mutex relaysMutex_;
    std::list<Relay> relays_;
};

}  // namespace bazarish::bot
