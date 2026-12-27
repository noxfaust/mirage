#include "mirage/exchange.hpp"

#include <utility>

#include "mirage/detail/overloaded.hpp"

namespace mirage
{

namespace
{

auto deliver(Exchange& exchange, Output out, Ns now) -> Delivery
{
    return {
        .execs = std::move(out.execs),
        .packets = exchange.feed.publish(std::move(out.md), now),
    };
}

}  // namespace

auto submit(Exchange& exchange, const Request& request, Ns now) -> Delivery
{
    return deliver(exchange, exchange.engine.handle(request, now), now);
}

auto snapshot(const Exchange& exchange, InstrumentId instrument) -> Snapshot
{
    return {
        .seq = exchange.feed.last_seq(),
        .instrument = instrument,
        .status = exchange.engine.status(instrument).value_or(TradingStatus::OPEN),
        .orders = exchange.engine.orders(instrument),
    };
}

auto control(Exchange& exchange, const backdoor::Command& command, Ns now) -> Delivery
{
    using namespace backdoor;
    auto& engine = exchange.engine;
    auto& feed = exchange.feed;
    return std::visit(
        detail::Overloaded{
            [&](const Halt& c)
            {
                return deliver(
                    exchange, engine.set_status(c.instrument, TradingStatus::HALTED, now), now);
            },
            [&](const Resume& c)
            {
                return deliver(
                    exchange, engine.set_status(c.instrument, TradingStatus::OPEN, now), now);
            },
            [&](const RejectNext& c)
            {
                engine.reject_next(c.count, c.reason);
                return Delivery{};
            },
            [&](const ClearBook& c)
            {
                return deliver(exchange, engine.clear_book(c.instrument, now), now);
            },
            [&](const InjectOrder& c)
            {
                return deliver(exchange, engine.inject(c.order, now), now);
            },
            [&](const SetFeedFaults& c)
            {
                feed.set_faults(c.faults);
                return Delivery{};
            },
            [&](const DropPackets& c)
            {
                feed.drop_next(c.count);
                return Delivery{};
            },
            [&](const PauseFeed&)
            {
                feed.pause();
                return Delivery{};
            },
            [&](const ResumeFeed&)
            {
                return Delivery{.packets = feed.resume()};
            },
        },
        command);
}

}  // namespace mirage
