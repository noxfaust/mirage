#pragma once

#include <chrono>
#include <expected>
#include <map>
#include <string>
#include <vector>

#include "mirage/net/connection.hpp"
#include "mirage/net/unique_fd.hpp"

namespace mirage::net
{

struct Received
{
    ConnectionId connection = 0;
    std::string bytes{};
};

struct Polled
{
    std::vector<Received> received{};
    // already closed by the server
    std::vector<ConnectionId> disconnected{};
};

// moves bytes over TCP; knows nothing about the protocol spoken
class TcpServer
{
public:
    static auto open(const std::string& host, int port) -> std::expected<TcpServer, std::string>;

    // the port actually bound, which differs from the requested one when that was 0
    auto port() const noexcept -> int;
    auto poll(std::chrono::milliseconds timeout) -> Polled;
    // writes `sends` first, then closes `closes`
    void apply(const std::vector<Send>& sends, const std::vector<ConnectionId>& closes);
    auto is_open(ConnectionId id) const -> bool;

private:
    struct Peer
    {
        UniqueFd fd{};
        // bytes the socket would not take yet
        std::string out{};
        bool dead = false;
    };

    explicit TcpServer(UniqueFd fd) noexcept;
    void flush(Peer& peer);
    void close_peer(ConnectionId id);

    UniqueFd m_fd{};
    std::map<ConnectionId, Peer> m_peers{};
    ConnectionId m_next_id = 1;
};

}  // namespace mirage::net
