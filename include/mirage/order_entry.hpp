#pragma once

#include <concepts>
#include <string_view>
#include <vector>

#include "mirage/exchange.hpp"
#include "mirage/net/connection.hpp"

namespace mirage
{

using net::ConnectionId;
using net::Send;

// what the network loop must do: write `sends` first, then close `closes`
struct Actions
{
    std::vector<Send> sends{};
    std::vector<ConnectionId> closes{};
    // reports for traders this gateway does not own; the router passes them on
    std::vector<ExecReport> execs{};
    std::vector<Packet> packets{};
};

// an order entry protocol: turns client bytes into exchange requests and reports into bytes;
// every call returns all the gateway has queued, including reports another gateway passed on
template <typename G>
concept order_entry = requires(
    G gateway, ConnectionId connection, std::string_view bytes, const ExecReport& report, Ns now) {
    { gateway.on_bytes(connection, bytes, now) } -> std::same_as<Actions>;
    gateway.on_disconnect(connection);
    { gateway.on_timer(now) } -> std::same_as<Actions>;
    // ignores reports for traders it does not own
    gateway.deliver(report, now);
    { gateway.take() } -> std::same_as<Actions>;
};

}  // namespace mirage
