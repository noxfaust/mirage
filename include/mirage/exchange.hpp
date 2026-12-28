#pragma once

#include <variant>
#include <vector>

#include "mirage/engine.hpp"
#include "mirage/feed.hpp"

namespace mirage
{

struct Exchange
{
    Engine engine;
    Feed feed{};
};

struct Delivery
{
    std::vector<ExecReport> execs{};
    std::vector<Packet> packets{};
};

// for feed recovery: apply updates with seq greater than this one
struct Snapshot
{
    SeqNum seq = 0;
    InstrumentId instrument = 0;
    TradingStatus status = TradingStatus::CLOSED;
    std::vector<RestingOrder> orders{};
};

auto submit(Exchange& exchange, const Request& request, Ns now) -> Delivery;
auto advance(Exchange& exchange, Ns now) -> Delivery;
auto snapshot(const Exchange& exchange, InstrumentId instrument) -> Snapshot;

namespace backdoor
{

// leaving an auction uncrosses the book
struct SetStatus
{
    InstrumentId instrument = 0;
    TradingStatus status = TradingStatus::HALTED;
};

// applies to every trader's requests
struct RejectNext
{
    int count = 1;
    RejectReason reason = RejectReason::INJECTED;
};

struct ClearBook
{
    InstrumentId instrument = 0;
};

// ignores RejectNext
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
