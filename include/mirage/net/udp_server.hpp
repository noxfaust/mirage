#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include "mirage/net/unique_fd.hpp"

namespace mirage::net
{

// where a datagram came from, so a reply can go back; host byte order
struct Peer
{
    std::uint32_t address = 0;
    std::uint16_t port = 0;
};

struct Datagram
{
    Peer from{};
    std::string bytes{};
};

// a bound UDP port that reads without blocking and replies to senders; knows nothing about the
// protocol
class UdpServer
{
public:
    static auto open(const std::string& host, int port) -> std::expected<UdpServer, std::string>;

    auto port() const -> int;
    // every datagram waiting now; empty if none
    auto receive() -> std::vector<Datagram>;
    void reply(const Peer& to, std::string_view bytes);

private:
    explicit UdpServer(UniqueFd fd) noexcept;

    UniqueFd m_fd{};
};

}  // namespace mirage::net
