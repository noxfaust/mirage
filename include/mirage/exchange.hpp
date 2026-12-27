#pragma once

#include <variant>
#include <vector>

#include "mirage/engine.hpp"
#include "mirage/feed.hpp"

namespace mirage
{

// the whole simulated venue: what protocol adapters and the backdoor talk to
struct Exchange
{
    Engine engine;
    Feed feed{};
};

// what goes back out: execution reports to traders and packets on the market data channel
struct Delivery
{
    std::vector<ExecReport> execs{};
    std::vector<Packet> packets{};
};

// book state for feed recovery; apply updates with seq greater than this one
struct Snapshot
{
    SeqNum seq = 0;
    InstrumentId instrument = 0;
    TradingStatus status = TradingStatus::CLOSED;
    std::vector<RestingOrder> orders{};
};

auto submit(Exchange& exchange, const Request& request, Ns now) -> Delivery;
// runs scheduled phase changes due by `now`; a server calls it on a timer
auto advance(Exchange& exchange, Ns now) -> Delivery;
auto snapshot(const Exchange& exchange, InstrumentId instrument) -> Snapshot;

namespace backdoor
{

// halt, resume, start or end an auction, close; leaving an auction uncrosses the book
struct SetStatus
{
    InstrumentId instrument = 0;
    TradingStatus status = TradingStatus::HALTED;
};

// the next `count` requests from anyone are rejected with `reason`
struct RejectNext
{
    int count = 1;
    RejectReason reason = RejectReason::INJECTED;
};

struct ClearBook
{
    InstrumentId instrument = 0;
};

// enters an order as any trader, ignoring RejectNext; for arranging the book
struct InjectOrder
{
    NewOrder order{};
};

struct SetFeedFaults
{
    FeedFaults faults{};
};

struct DropPackets
{
    int count = 1;
};

struct PauseFeed
{
};

struct ResumeFeed
{
};

using Command = std::variant<
    SetStatus, RejectNext, ClearBook, InjectOrder, SetFeedFaults, DropPackets, PauseFeed,
    ResumeFeed>;

}  // namespace backdoor

auto control(Exchange& exchange, const backdoor::Command& command, Ns now) -> Delivery;

}  // namespace mirage
