#include "fix_listener.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <format>
#include <utility>
#include <vector>

namespace mirage::server
{

auto FixListener::open(const std::string& host, int port) -> std::expected<FixListener, std::string>
{
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        return std::unexpected(std::format("socket: {}", std::strerror(errno)));
    }
    FixListener listener(fd);
    int on = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    if (::inet_pton(AF_INET, host.c_str(), &address.sin_addr) != 1)
    {
        return std::unexpected(std::format("fix host \"{}\" is not an IPv4 address", host));
    }
    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof address) < 0 ||
        ::listen(fd, SOMAXCONN) < 0)
    {
        return std::unexpected(
            std::format("cannot listen on {}:{}: {}", host, port, std::strerror(errno)));
    }
    return listener;
}

FixListener::FixListener(int fd) noexcept
    : m_fd(fd)
{
}

FixListener::FixListener(FixListener&& other) noexcept
    : m_fd(std::exchange(other.m_fd, -1)),
      m_peers(std::move(other.m_peers)),
      m_next_id(other.m_next_id)
{
    other.m_peers.clear();
}

FixListener::~FixListener()
{
    for (auto& [id, peer] : m_peers)
    {
        ::close(peer.fd);
    }
    if (m_fd >= 0)
    {
        ::close(m_fd);
    }
}

auto FixListener::port() const noexcept -> int
{
    sockaddr_in address{};
    socklen_t length = sizeof address;
    ::getsockname(m_fd, reinterpret_cast<sockaddr*>(&address), &length);
    return ntohs(address.sin_port);
}

void FixListener::poll(fix::Gateway& gateway, Ns now, std::chrono::milliseconds timeout)
{
    std::vector<pollfd> fds{{.fd = m_fd, .events = POLLIN, .revents = 0}};
    std::vector<fix::ConnectionId> ids{0};
    for (const auto& [id, peer] : m_peers)
    {
        short events = POLLIN;
        if (!peer.out.empty())
        {
            events |= POLLOUT;
        }
        fds.push_back({.fd = peer.fd, .events = events, .revents = 0});
        ids.push_back(id);
    }
    // EINTR (Ctrl-C) or a timeout both just return to the main loop
    if (::poll(fds.data(), fds.size(), static_cast<int>(timeout.count())) <= 0)
    {
        return;
    }

    if (fds[0].revents & POLLIN)
    {
        while (true)
        {
            int fd = ::accept4(m_fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (fd < 0)
            {
                break;
            }
            int on = 1;
            // FIX messages are small and latency matters more than packing them
            ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
            m_peers[m_next_id++] = Peer{.fd = fd};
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
                auto n = ::recv(found->second.fd, buffer, sizeof buffer, 0);
                if (n > 0)
                {
                    apply(gateway.on_bytes(id, {buffer, static_cast<std::size_t>(n)}, now));
                    found = m_peers.find(id);
                    if (found == m_peers.end())
                    {
                        break;
                    }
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

    std::vector<fix::ConnectionId> dead;
    for (const auto& [id, peer] : m_peers)
    {
        if (peer.dead)
        {
            dead.push_back(id);
        }
    }
    for (auto id : dead)
    {
        gateway.on_disconnect(id);
        close_peer(id);
    }
}

void FixListener::apply(const fix::Actions& actions)
{
    for (const auto& send : actions.sends)
    {
        auto found = m_peers.find(send.connection);
        if (found != m_peers.end())
        {
            found->second.out += send.bytes;
            flush(found->second);
        }
    }
    for (auto id : actions.closes)
    {
        close_peer(id);
    }
}

void FixListener::flush(Peer& peer)
{
    while (!peer.out.empty())
    {
        auto n = ::send(peer.fd, peer.out.data(), peer.out.size(), MSG_NOSIGNAL);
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

void FixListener::close_peer(fix::ConnectionId id)
{
    auto found = m_peers.find(id);
    if (found == m_peers.end())
    {
        return;
    }
    // shortcut: a Logout that did not fit in the socket buffer is lost on close; it is tiny
    flush(found->second);
    ::close(found->second.fd);
    m_peers.erase(found);
}

}  // namespace mirage::server
