#pragma once

#include <functional>
#include <list>
#include <map>
#include <unordered_map>
#include <variant>
#include <vector>

#include "mirage/types.hpp"

namespace mirage
{

struct NewOrder
{
    TraderId trader = 0;
    ClientOrderId client_order_id = 0;
    InstrumentId instrument = 0;
    Side side = Side::BUY;
    OrderType type = OrderType::LIMIT;
    TimeInForce tif = TimeInForce::DAY;
    Price price = 0;
    Qty qty = 0;
    bool post_only = false;
};

struct CancelOrder
{
    TraderId trader = 0;
    ClientOrderId client_order_id = 0;
    OrderId order_id = 0;
};

// qty is the new total order quantity, like FIX OrderQty on a cancel/replace
struct ReplaceOrder
{
    TraderId trader = 0;
    ClientOrderId client_order_id = 0;
    OrderId order_id = 0;
    Price price = 0;
    Qty qty = 0;
};

using Request = std::variant<NewOrder, CancelOrder, ReplaceOrder>;

enum class ExecType
{
    NEW,
    REJECTED,
    TRADE,
    CANCELED,
    REPLACED,
    // a cancel or replace was refused; the order itself is unchanged
    CANCEL_REJECTED,
};

// one report to one trader; adapters turn it into a FIX ExecutionReport, an SBE message, ...
struct ExecReport
{
    TraderId trader = 0;
    ExecType type = ExecType::NEW;
    OrderId order_id = 0;
    ClientOrderId client_order_id = 0;
    InstrumentId instrument = 0;
    Side side = Side::BUY;
    Price price = 0;
    Qty leaves_qty = 0;
    Qty cum_qty = 0;
    Price last_price = 0;
    Qty last_qty = 0;
    TradeId trade_id = 0;
    bool aggressor = false;
    RejectReason reject_reason = RejectReason::NONE;
    CancelReason cancel_reason = CancelReason::NONE;
    Ns time = 0;
};

enum class MdType
{
    ADD,
    // resting quantity changed in place; queue priority kept
    MODIFY,
    DELETE,
    TRADE,
    STATUS,
};

// market-by-order update; for TRADE, order_id is the passive order and side is the aggressor's
// (auction trades have no aggressor: order_id is 0)
struct MdUpdate
{
    MdType type = MdType::ADD;
    InstrumentId instrument = 0;
    OrderId order_id = 0;
    Side side = Side::BUY;
    Price price = 0;
    Qty qty = 0;
    TradeId trade_id = 0;
    TradingStatus status = TradingStatus::CONTINUOUS;
    Ns time = 0;
};

struct Output
{
    std::vector<ExecReport> execs;
    std::vector<MdUpdate> md;
};

struct RestingOrder
{
    OrderId id = 0;
    TraderId trader = 0;
    ClientOrderId client_order_id = 0;
    Side side = Side::BUY;
    Price price = 0;
    Qty qty = 0;
    Qty leaves = 0;
    Qty cum = 0;
};

// venue-agnostic matching: price-time priority books for a fixed set of instruments
class Engine
{
public:
    explicit Engine(const std::vector<Instrument>& instruments);

    // applies due phase changes first, so the request sees the right phase
    auto handle(const Request& request, Ns now) -> Output;
    // applies phase changes due by `now`: schedule and timed halts or auctions after a limit breach
    auto advance(Ns now) -> Output;

    // backdoor hooks; strategies never reach these
    auto set_status(InstrumentId instrument, TradingStatus status, Ns now) -> Output;
    auto clear_book(InstrumentId instrument, Ns now) -> Output;
    void reject_next(int count, RejectReason reason) noexcept;
    // enters an order without the reject_next fault, e.g. to seed the book
    auto inject(const NewOrder& order, Ns now) -> Output;

    // resting orders in priority order, bids first
    auto orders(InstrumentId instrument) const -> std::vector<RestingOrder>;
    auto status(InstrumentId instrument) const -> std::optional<TradingStatus>;
    auto best(InstrumentId instrument, Side side) const -> std::optional<Price>;

private:
    // shortcut: std::map + std::list allocates per order; swap for flat arrays once benchmarks need
    // it
    using Queue = std::list<RestingOrder>;
    using Bids = std::map<Price, Queue, std::greater<>>;
    using Asks = std::map<Price, Queue, std::less<>>;

    struct Book
    {
        Instrument instrument;
        TradingStatus status = TradingStatus::CONTINUOUS;
        std::optional<Price> reference_price{};
        std::optional<Price> last_price{};
        // sorted by time
        std::vector<PhaseChange> pending{};
        Bids bids{};
        Asks asks{};
    };

    struct Location
    {
        InstrumentId instrument = 0;
        Side side = Side::BUY;
        Price price = 0;
        Queue::iterator it{};
    };

    void new_order(const NewOrder& order, Ns now, Output& out);
    void cancel(const CancelOrder& cancel, Ns now, Output& out);
    void replace(const ReplaceOrder& replace, Ns now, Output& out);

    auto take_injected_reject() noexcept -> RejectReason;
    auto check_price(const Book& book, Price price) const -> RejectReason;
    // the limit a trade at `price` breaks; `last_price` is the one from before the order matched
    auto broken_limit(const Book& book, std::optional<Price> last_price, Price price) const
        -> const PriceLimit*;
    auto check_qty(const Book& book, Qty qty) const -> RejectReason;
    // quantity `order` could trade right now, honouring STP
    auto fillable_qty(const Book& book, const RestingOrder& order, bool is_market) const -> Qty;
    // matches `order` against the book; returns false if STP cancelled the aggressor
    auto match(Book& book, RestingOrder& order, bool is_market, Ns now, Output& out) -> bool;
    void uncross(Book& book, Ns now, Output& out);
    // publishes a resting order after it traded: shrunk in place, or gone
    void settle(Book& book, RestingOrder& resting, Ns now, Output& out);
    void change_status(Book& book, TradingStatus status, Ns now, Output& out);
    void on_limit_broken(Book& book, const PriceLimit& limit, Ns now, Output& out);
    void pull_all(Book& book, CancelReason reason, Ns now, Output& out);
    void rest(Book& book, RestingOrder order, Ns now, Output& out);
    auto remove(Location location) -> RestingOrder;

    // ordered so multi-instrument output is deterministic
    std::map<InstrumentId, Book> m_books;
    std::unordered_map<OrderId, Location> m_orders;
    OrderId m_next_order_id = 1;
    TradeId m_next_trade_id = 1;
    int m_reject_count = 0;
    RejectReason m_reject_reason = RejectReason::INJECTED;
};

}  // namespace mirage
