#pragma once

#include <expected>
#include <string>
#include <string_view>

#include "mirage/net/unique_fd.hpp"

namespace mirage::net
{

// sends datagrams to one address: a host, or a multicast group; knows nothing about the protocol
class UdpSender
{
public:
    static auto open(const std::string& host, int port) -> std::expected<UdpSender, std::string>;

    // a datagram the socket cannot take right now is lost, as it would be on the wire
    void send(std::string_view datagram);

private:
    explicit UdpSender(UniqueFd fd) noexcept;

    UniqueFd m_fd{};
};

}  // namespace mirage::net
