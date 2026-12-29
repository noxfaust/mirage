#pragma once

#include <tuple>
#include <utility>
#include <vector>

#include "mirage/exchange.hpp"
#include "mirage/order_entry.hpp"

namespace mirage
{

// owns the exchange's clock and backdoor, and carries reports between order entry gateways so a
// trade between two protocols reaches both sides; gateways must give out disjoint trader ids
template <order_entry... Gateways>
class Router
{
public:
    explicit Router(Exchange& exchange, Gateways&... gateways)
        : m_exchange(exchange),
          m_gateways(gateways...)
    {
    }

    // takes the reports and market data out of a gateway's actions; returns the market data
    auto route(Actions& actions, Ns now) -> std::vector<Packet>
    {
        for (const auto& report : actions.execs)
        {
            deliver(report, now);
        }
        actions.execs.clear();
        return std::exchange(actions.packets, {});
    }

    auto advance(Ns now) -> std::vector<Packet>
    {
        return dispatch(mirage::advance(m_exchange, now), now);
    }

    auto control(const backdoor::Command& command, Ns now) -> std::vector<Packet>
    {
        return dispatch(mirage::control(m_exchange, command, now), now);
    }

private:
    auto dispatch(Delivery delivery, Ns now) -> std::vector<Packet>
    {
        for (const auto& report : delivery.execs)
        {
            deliver(report, now);
        }
        return std::move(delivery.packets);
    }

    void deliver(const ExecReport& report, Ns now)
    {
        std::apply(
            [&](auto&... gateway)
            {
                (gateway.deliver(report, now), ...);
            },
            m_gateways);
    }

    Exchange& m_exchange;
    std::tuple<Gateways&...> m_gateways;
};

}  // namespace mirage
