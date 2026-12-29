#include "mirage/net/tcp_server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>

#include <cerrno>
#include <cstring>
#include <format>
#include <utility>
#include <vector>

namespace mirage::net
{

auto TcpServer::open(const std::string& host, int port) -> std::expected<TcpServer, std::string>
{
    UniqueFd fd(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!fd)
    {
        return std::unexpected(std::format("socket: {}", std::strerror(errno)));
    }
    int on = 1;
    ::setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    if (::inet_pton(AF_INET, host.c_str(), &address.sin_addr) != 1)
    {
        return std::unexpected(std::format("host \"{}\" is not an IPv4 address", host));
    }
    if (::bind(fd.get(), reinterpret_cast<sockaddr*>(&address), sizeof address) < 0 ||
        ::listen(fd.get(), SOMAXCONN) < 0)
    {
        return std::unexpected(
            std::format("cannot listen on {}:{}: {}", host, port, std::strerror(errno)));
    }
    return TcpServer(std::move(fd));
}

TcpServer::TcpServer(UniqueFd fd) noexcept
    : m_fd(std::move(fd))
{
}

auto TcpServer::port() const noexcept -> int
{
    sockaddr_in address{};
    socklen_t length = sizeof address;
    ::getsockname(m_fd.get(), reinterpret_cast<sockaddr*>(&address), &length);
    return ntohs(address.sin_port);
}

auto TcpServer::poll(std::chrono::milliseconds timeout) -> Polled
{
    Polled polled;
    std::vector<pollfd> fds{{.fd = m_fd.get(), .events = POLLIN, .revents = 0}};
    std::vector<ConnectionId> ids{0};
    for (const auto& [id, peer] : m_peers)
    {
        short events = POLLIN;
        if (!peer.out.empty())
        {
            events |= POLLOUT;
        }
        fds.push_back({.fd = peer.fd.get(), .events = events, .revents = 0});
        ids.push_back(id);
    }
    // EINTR (Ctrl-C) or a timeout both just return to the main loop
    if (::poll(fds.data(), fds.size(), static_cast<int>(timeout.count())) <= 0)
    {
        return polled;
    }

    if (fds[0].revents & POLLIN)
    {
        while (true)
        {
            UniqueFd fd(::accept4(m_fd.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
            if (!fd)
            {
                break;
            }
            int on = 1;
            // order entry messages are small and latency matters more than packing them
            ::setsockopt(fd.get(), IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
            m_peers[m_next_id++] = Peer{.fd = std::move(fd)};
        }
    }

    for (std::size_t i = 1; i < fds.size(); ++i)
    {
        auto id = ids[i];
        auto found = m_peers.find(id);
        if (found == m_peers.end())
        {
            continue;
        }
        if (fds[i].revents & POLLOUT)
        {
            flush(found->second);
        }
        if (fds[i].revents & (POLLIN | POLLHUP | POLLERR))
        {
            char buffer[65536];
            while (true)
            {
                auto n = ::recv(found->second.fd.get(), buffer, sizeof buffer, 0);
                if (n > 0)
                {
                    polled.received.push_back(
                        {.connection = id, .bytes = {buffer, static_cast<std::size_t>(n)}});
                    continue;
                }
                if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                {
                    break;
                }
                found->second.dead = true;
                break;
            }
        }
    }

    std::vector<ConnectionId> dead;
    for (const auto& [id, peer] : m_peers)
    {
        if (peer.dead)
        {
            dead.push_back(id);
        }
    }
    for (auto id : dead)
    {
        close_peer(id);
        polled.disconnected.push_back(id);
    }
    return polled;
}

void TcpServer::apply(const std::vector<Send>& sends, const std::vector<ConnectionId>& closes)
{
    for (const auto& send : sends)
    {
        auto found = m_peers.find(send.connection);
        if (found != m_peers.end())
        {
            found->second.out += send.bytes;
            flush(found->second);
        }
    }
    for (auto id : closes)
    {
        close_peer(id);
    }
}

auto TcpServer::is_open(ConnectionId id) const -> bool
{
    return m_peers.contains(id);
}

void TcpServer::flush(Peer& peer)
{
    while (!peer.out.empty())
    {
        auto n = ::send(peer.fd.get(), peer.out.data(), peer.out.size(), MSG_NOSIGNAL);
        if (n > 0)
        {
            peer.out.erase(0, static_cast<std::size_t>(n));
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            return;
        }
        peer.dead = true;
        return;
    }
}

void TcpServer::close_peer(ConnectionId id)
{
    auto found = m_peers.find(id);
    if (found == m_peers.end())
    {
        return;
    }
    // shortcut: a Logout that did not fit in the socket buffer is lost on close; it is tiny
    flush(found->second);
    m_peers.erase(found);
}

}  // namespace mirage::net
