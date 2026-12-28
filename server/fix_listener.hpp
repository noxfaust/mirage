#pragma once

#include <chrono>
#include <expected>
#include <map>
#include <string>

#include "mirage/fix/gateway.hpp"

namespace mirage::server
{

// the TCP side of FIX order entry: accepts clients and moves bytes between them and a gateway
class FixListener
{
public:
    static auto open(const std::string& host, int port) -> std::expected<FixListener, std::string>;

    FixListener(FixListener&& other) noexcept;
    FixListener& operator=(FixListener&&) = delete;
    FixListener(const FixListener&) = delete;
    FixListener& operator=(const FixListener&) = delete;
    ~FixListener();

    // the port actually bound, which differs from the requested one when that was 0
    auto port() const noexcept -> int;
    // waits up to `timeout` for network activity and hands it to the gateway
    void poll(fix::Gateway& gateway, Ns now, std::chrono::milliseconds timeout);
    // writes the gateway's replies and closes the connections it asked to close
    void apply(const fix::Actions& actions);

private:
    struct Peer
    {
        int fd = -1;
        // bytes the socket would not take yet
        std::string out{};
        bool dead = false;
    };

    explicit FixListener(int fd) noexcept;
    void flush(Peer& peer);
    void close_peer(fix::ConnectionId id);

    int m_fd = -1;
    std::map<fix::ConnectionId, Peer> m_peers{};
    fix::ConnectionId m_next_id = 1;
};

}  // namespace mirage::server
