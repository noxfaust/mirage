#include "mirage/net/udp_sender.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <format>
#include <utility>

namespace mirage::net
{

auto UdpSender::open(const std::string& host, int port) -> std::expected<UdpSender, std::string>
{
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    if (::inet_pton(AF_INET, host.c_str(), &address.sin_addr) != 1)
    {
        return std::unexpected(std::format("host \"{}\" is not an IPv4 address", host));
    }
    // shortcut: multicast goes out the default interface with TTL 1; make both settings when a
    // feed has to leave the machine
    UniqueFd fd(::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!fd)
    {
        return std::unexpected(std::format("socket: {}", std::strerror(errno)));
    }
    // fixes the destination once, so each send skips the address and route lookup
    if (::connect(fd.get(), reinterpret_cast<sockaddr*>(&address), sizeof address) < 0)
    {
        return std::unexpected(
            std::format("cannot send to {}:{}: {}", host, port, std::strerror(errno)));
    }
    return UdpSender(std::move(fd));
}

UdpSender::UdpSender(UniqueFd fd) noexcept
    : m_fd(std::move(fd))
{
}

void UdpSender::send(std::string_view datagram)
{
    // a connected socket reports an earlier ICMP unreachable here; losing it is fine for a feed
    ::send(m_fd.get(), datagram.data(), datagram.size(), 0);
}

}  // namespace mirage::net
