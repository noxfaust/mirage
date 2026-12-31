#include "mirage/net/udp_server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <cerrno>
#include <cstring>
#include <format>
#include <utility>

namespace mirage::net
{

auto UdpServer::open(const std::string& host, int port) -> std::expected<UdpServer, std::string>
{
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    if (::inet_pton(AF_INET, host.c_str(), &address.sin_addr) != 1)
    {
        return std::unexpected(std::format("host \"{}\" is not an IPv4 address", host));
    }
    UniqueFd fd(::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!fd)
    {
        return std::unexpected(std::format("socket: {}", std::strerror(errno)));
    }
    if (::bind(fd.get(), reinterpret_cast<sockaddr*>(&address), sizeof address) < 0)
    {
        return std::unexpected(
            std::format("cannot listen on {}:{}: {}", host, port, std::strerror(errno)));
    }
    return UdpServer(std::move(fd));
}

UdpServer::UdpServer(UniqueFd fd) noexcept
    : m_fd(std::move(fd))
{
}

auto UdpServer::port() const -> int
{
    sockaddr_in address{};
    socklen_t length = sizeof address;
    ::getsockname(m_fd.get(), reinterpret_cast<sockaddr*>(&address), &length);
    return ntohs(address.sin_port);
}

auto UdpServer::receive() -> std::vector<Datagram>
{
    std::vector<Datagram> out;
    // the largest UDP payload, so nothing is cut short
    char buffer[65536];
    while (true)
    {
        sockaddr_in from{};
        socklen_t length = sizeof from;
        auto n = ::recvfrom(
            m_fd.get(), buffer, sizeof buffer, 0, reinterpret_cast<sockaddr*>(&from), &length);
        if (n < 0)
        {
            return out;
        }
        out.push_back({
            .from = {.address = ntohl(from.sin_addr.s_addr), .port = ntohs(from.sin_port)},
            .bytes = std::string(buffer, static_cast<std::size_t>(n)),
        });
    }
}

void UdpServer::reply(const Peer& to, std::string_view bytes)
{
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(to.port);
    address.sin_addr.s_addr = htonl(to.address);
    // a reply the socket cannot take right now is lost; the client asks again
    ::sendto(
        m_fd.get(), bytes.data(), bytes.size(), 0, reinterpret_cast<sockaddr*>(&address),
        sizeof address);
}

}  // namespace mirage::net
