#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "mirage/net/tcp_server.hpp"
#include "mirage/net/udp_sender.hpp"
#include "mirage/net/udp_server.hpp"
#include "mirage/net/unique_fd.hpp"
#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

namespace
{

auto loopback(int port) -> sockaddr_in
{
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return address;
}

auto receive(const net::UniqueFd& fd) -> std::string
{
    char buffer[256];
    auto n = ::recv(fd.get(), buffer, sizeof buffer, 0);
    return n > 0 ? std::string(buffer, static_cast<std::size_t>(n)) : std::string();
}

// polls until something arrives or a second passes
auto poll_until_event(net::TcpServer& server) -> net::Polled
{
    for (int i = 0; i < 100; ++i)
    {
        auto polled = server.poll(std::chrono::milliseconds(10));
        if (!polled.received.empty() || !polled.disconnected.empty())
        {
            return polled;
        }
    }
    return {};
}

}  // namespace

int main()
{
    // tcp: bytes both ways, then the client hanging up shows as a disconnect
    {
        auto server = net::TcpServer::open("127.0.0.1", 0);
        expect(server.has_value(), true);
        net::UniqueFd client(::socket(AF_INET, SOCK_STREAM, 0));
        auto address = loopback(server->port());
        expect(::connect(client.get(), reinterpret_cast<sockaddr*>(&address), sizeof address), 0);
        ::send(client.get(), "hello", 5, 0);
        auto polled = poll_until_event(*server);
        expect(polled.received.size(), std::size_t{1});
        auto id = polled.received[0].connection;
        expect(polled.received[0].bytes, std::string("hello"));
        server->apply({{.connection = id, .bytes = "world"}}, {});
        expect(receive(client), std::string("world"));
        client.reset();
        expect(poll_until_event(*server).disconnected, std::vector<net::ConnectionId>{id});
        expect(server->is_open(id), false);
    }

    // udp: a datagram reaches a listening socket intact
    {
        net::UniqueFd receiver(::socket(AF_INET, SOCK_DGRAM, 0));
        auto address = loopback(0);
        ::bind(receiver.get(), reinterpret_cast<sockaddr*>(&address), sizeof address);
        socklen_t length = sizeof address;
        ::getsockname(receiver.get(), reinterpret_cast<sockaddr*>(&address), &length);
        auto sender = net::UdpSender::open("127.0.0.1", ntohs(address.sin_port));
        expect(sender.has_value(), true);
        sender->send("packet");
        expect(receive(receiver), std::string("packet"));
        expect(net::UdpSender::open("nowhere", 1).has_value(), false);
    }
    // udp server: reads what arrives and replies to whoever sent it
    {
        auto server = net::UdpServer::open("127.0.0.1", 0);
        expect(server.has_value(), true);
        expect(server->receive().empty(), true);
        net::UniqueFd client(::socket(AF_INET, SOCK_DGRAM, 0));
        auto mine = loopback(0);
        ::bind(client.get(), reinterpret_cast<sockaddr*>(&mine), sizeof mine);
        auto to = loopback(server->port());
        ::sendto(client.get(), "ask", 3, 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
        std::vector<net::Datagram> got;
        for (int i = 0; i < 100 && got.empty(); ++i)
        {
            got = server->receive();
        }
        expect(got.size(), std::size_t{1});
        expect(got[0].bytes, std::string("ask"));
        server->reply(got[0].from, "answer");
        expect(receive(client), std::string("answer"));
        expect(net::UdpServer::open("nowhere", 1).has_value(), false);
    }
    std::println("net tests passed");
}
