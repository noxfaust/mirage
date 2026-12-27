#include "mirage/engine.hpp"

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace mirage
{

namespace
{

template <typename... Fs>
struct Overloaded : Fs...
{
    using Fs::operator()...;
};

auto opposite(Side side) noexcept -> Side
{
    return side == Side::BUY ? Side::SELL : Side::BUY;
}

// can an order on `side` limited at `limit` trade at `price`
auto crosses(Side side, Price limit, Price price) noexcept -> bool
{
    return side == Side::BUY ? price <= limit : price >= limit;
}

// calls `f` with the bids or the asks of `book`; deduced so it works on Engine's private Book
template <typename BookT, typename F>
decltype(auto) on_side(BookT& book, Side side, F&& f)
{
    if (side == Side::BUY)
    {
        return f(book.bids);
    }
    return f(book.asks);
}

auto report(const RestingOrder& order, InstrumentId instrument, ExecType type, Ns now) -> ExecReport
{
    return {
        .trader = order.trader,
        .type = type,
        .order_id = order.id,
        .client_order_id = order.client_order_id,
        .instrument = instrument,
        .side = order.side,
        .price = order.price,
        .leaves_qty = order.leaves,
        .cum_qty = order.cum,
        .time = now,
    };
}

auto cancelled(const RestingOrder& order, InstrumentId instrument, CancelReason reason, Ns now)
    -> ExecReport
{
    auto r = report(order, instrument, ExecType::CANCELED, now);
    r.leaves_qty = 0;
    r.cancel_reason = reason;
    return r;
}

auto traded(
    const RestingOrder& order, InstrumentId instrument, Price price, Qty qty, TradeId trade_id,
    bool aggressor, Ns now) -> ExecReport
{
    auto r = report(order, instrument, ExecType::TRADE, now);
    r.last_price = price;
    r.last_qty = qty;
    r.trade_id = trade_id;
    r.aggressor = aggressor;
    return r;
}

auto book_update(MdType type, const RestingOrder& order, InstrumentId instrument, Ns now)
    -> MdUpdate
{
    return {
        .type = type,
        .instrument = instrument,
        .order_id = order.id,
        .side = order.side,
        .price = order.price,
        .qty = order.leaves,
        .time = now,
    };
}

}  // namespace

Engine::Engine(const std::vector<Instrument>& instruments)
{
    for (const auto& instrument : instruments)
    {
        m_books.emplace(
            instrument.id,
            Book{.instrument = instrument, .reference_price = instrument.reference_price});
    }
}

auto Engine::handle(const Request& request, Ns now) -> Output
{
    Output out;
    std::visit(
        Overloaded{
            [&](const NewOrder& order)
            {
                new_order(order, now, out);
            },
            [&](const CancelOrder& order)
            {
                cancel(order, now, out);
            },
            [&](const ReplaceOrder& order)
            {
                replace(order, now, out);
            },
        },
        request);
    return out;
}

auto Engine::set_status(InstrumentId instrument, TradingStatus status, Ns now) -> Output
{
    auto found = m_books.find(instrument);
    if (found == m_books.end())
    {
        return {};
    }
    found->second.status = status;
    Output out;
    out.md.push_back(
        {.type = MdType::STATUS, .instrument = instrument, .status = status, .time = now});
    return out;
}

auto Engine::clear_book(InstrumentId instrument, Ns now) -> Output
{
    Output out;
    for (const auto& order : orders(instrument))
    {
        auto gone = remove(m_orders.at(order.id));
        out.execs.push_back(cancelled(gone, instrument, CancelReason::EXCHANGE, now));
        out.md.push_back(book_update(MdType::DELETE, gone, instrument, now));
    }
    return out;
}

void Engine::reject_next(int count, RejectReason reason) noexcept
{
    m_reject_count = count;
    m_reject_reason = reason;
}

auto Engine::inject(const NewOrder& order, Ns now) -> Output
{
    Output out;
    auto pending = std::exchange(m_reject_count, 0);
    new_order(order, now, out);
    m_reject_count = pending;
    return out;
}

auto Engine::orders(InstrumentId instrument) const -> std::vector<RestingOrder>
{
    std::vector<RestingOrder> result;
    auto found = m_books.find(instrument);
    if (found == m_books.end())
    {
        return result;
    }
    auto append = [&](const auto& levels)
    {
        for (const auto& [price, queue] : levels)
        {
            result.insert(result.end(), queue.begin(), queue.end());
        }
    };
    append(found->second.bids);
    append(found->second.asks);
    return result;
}

auto Engine::status(InstrumentId instrument) const -> std::optional<TradingStatus>
{
    auto found = m_books.find(instrument);
    if (found == m_books.end())
    {
        return std::nullopt;
    }
    return found->second.status;
}

auto Engine::best(InstrumentId instrument, Side side) const -> std::optional<Price>
{
    auto found = m_books.find(instrument);
    if (found == m_books.end())
    {
        return std::nullopt;
    }
    return on_side(
        found->second, side,
        [](const auto& levels) -> std::optional<Price>
        {
            if (levels.empty())
            {
                return std::nullopt;
            }
            return levels.begin()->first;
        });
}

void Engine::new_order(const NewOrder& request, Ns now, Output& out)
{
    bool is_market = request.type == OrderType::MARKET;
    RestingOrder order{
        .trader = request.trader,
        .client_order_id = request.client_order_id,
        .side = request.side,
        .price = is_market ? 0 : request.price,
        .qty = request.qty,
        .leaves = request.qty,
    };
    auto rejected = [&](RejectReason reason)
    {
        auto r = report(order, request.instrument, ExecType::REJECTED, now);
        r.leaves_qty = 0;
        r.reject_reason = reason;
        out.execs.push_back(r);
    };

    if (auto reason = take_injected_reject(); reason != RejectReason::NONE)
    {
        return rejected(reason);
    }
    auto found = m_books.find(request.instrument);
    if (found == m_books.end())
    {
        return rejected(RejectReason::UNKNOWN_INSTRUMENT);
    }
    auto& book = found->second;
    if (book.status != TradingStatus::OPEN)
    {
        return rejected(RejectReason::MARKET_CLOSED);
    }
    if (is_market && (!book.instrument.allow_market || request.post_only))
    {
        return rejected(RejectReason::ORDER_TYPE_NOT_ALLOWED);
    }
    if (auto reason = check_qty(book, request.qty); reason != RejectReason::NONE)
    {
        return rejected(reason);
    }
    if (auto reason = is_market ? RejectReason::NONE : check_price(book, request.price);
        reason != RejectReason::NONE)
    {
        return rejected(reason);
    }
    if (request.post_only)
    {
        auto best_opposite = best(request.instrument, opposite(request.side));
        if (best_opposite && crosses(request.side, request.price, *best_opposite))
        {
            return rejected(RejectReason::POST_ONLY_WOULD_CROSS);
        }
    }

    order.id = m_next_order_id++;
    out.execs.push_back(report(order, request.instrument, ExecType::NEW, now));

    if (request.tif == TimeInForce::FOK && fillable_qty(book, order, is_market) < order.qty)
    {
        out.execs.push_back(cancelled(order, request.instrument, CancelReason::UNFILLED, now));
        return;
    }
    if (!match(book, order, is_market, now, out) || order.leaves == 0)
    {
        return;
    }
    if (is_market || request.tif != TimeInForce::DAY)
    {
        out.execs.push_back(cancelled(order, request.instrument, CancelReason::UNFILLED, now));
        return;
    }
    rest(book, order, now, out);
}

void Engine::cancel(const CancelOrder& request, Ns now, Output& out)
{
    auto refuse = [&](RejectReason reason)
    {
        out.execs.push_back({
            .trader = request.trader,
            .type = ExecType::CANCEL_REJECTED,
            .order_id = request.order_id,
            .client_order_id = request.client_order_id,
            .reject_reason = reason,
            .time = now,
        });
    };

    if (auto reason = take_injected_reject(); reason != RejectReason::NONE)
    {
        return refuse(reason);
    }
    auto found = m_orders.find(request.order_id);
    if (found == m_orders.end() || found->second.it->trader != request.trader)
    {
        return refuse(RejectReason::UNKNOWN_ORDER);
    }
    auto instrument = found->second.instrument;
    auto gone = remove(found->second);
    // the report carries the cancel request's id, as FIX does
    gone.client_order_id = request.client_order_id;
    out.execs.push_back(cancelled(gone, instrument, CancelReason::REQUESTED, now));
    out.md.push_back(book_update(MdType::DELETE, gone, instrument, now));
}

void Engine::replace(const ReplaceOrder& request, Ns now, Output& out)
{
    auto refuse = [&](RejectReason reason)
    {
        out.execs.push_back({
            .trader = request.trader,
            .type = ExecType::CANCEL_REJECTED,
            .order_id = request.order_id,
            .client_order_id = request.client_order_id,
            .reject_reason = reason,
            .time = now,
        });
    };

    if (auto reason = take_injected_reject(); reason != RejectReason::NONE)
    {
        return refuse(reason);
    }
    auto found = m_orders.find(request.order_id);
    if (found == m_orders.end() || found->second.it->trader != request.trader)
    {
        return refuse(RejectReason::UNKNOWN_ORDER);
    }
    auto location = found->second;
    auto& book = m_books.at(location.instrument);
    auto instrument = location.instrument;
    if (book.status != TradingStatus::OPEN)
    {
        return refuse(RejectReason::MARKET_CLOSED);
    }
    if (auto reason = check_price(book, request.price); reason != RejectReason::NONE)
    {
        return refuse(reason);
    }
    if (auto reason = check_qty(book, request.qty); reason != RejectReason::NONE)
    {
        return refuse(reason);
    }
    auto& order = *location.it;
    Qty leaves = request.qty - order.cum;
    if (leaves <= 0)
    {
        return refuse(RejectReason::QTY_OUT_OF_RANGE);
    }

    // shrinking in place keeps queue priority; a new price or more size goes to the back
    if (request.price == order.price && leaves <= order.leaves)
    {
        order.qty = request.qty;
        order.leaves = leaves;
        order.client_order_id = request.client_order_id;
        out.execs.push_back(report(order, instrument, ExecType::REPLACED, now));
        out.md.push_back(book_update(MdType::MODIFY, order, instrument, now));
        return;
    }
    auto moved = remove(location);
    out.md.push_back(book_update(MdType::DELETE, moved, instrument, now));
    moved.price = request.price;
    moved.qty = request.qty;
    moved.leaves = leaves;
    moved.client_order_id = request.client_order_id;
    out.execs.push_back(report(moved, instrument, ExecType::REPLACED, now));
    if (match(book, moved, false, now, out) && moved.leaves > 0)
    {
        rest(book, moved, now, out);
    }
}

auto Engine::take_injected_reject() noexcept -> RejectReason
{
    if (m_reject_count <= 0)
    {
        return RejectReason::NONE;
    }
    --m_reject_count;
    return m_reject_reason;
}

auto Engine::check_price(const Book& book, Price price) const -> RejectReason
{
    const auto& instrument = book.instrument;
    if (price % instrument.tick_size != 0)
    {
        return RejectReason::BAD_PRICE_TICK;
    }
    if (instrument.price_band > 0 && book.reference_price &&
        std::abs(price - *book.reference_price) > instrument.price_band)
    {
        return RejectReason::PRICE_OUT_OF_BAND;
    }
    return RejectReason::NONE;
}

auto Engine::check_qty(const Book& book, Qty qty) const -> RejectReason
{
    const auto& instrument = book.instrument;
    if (qty < instrument.min_qty || qty > instrument.max_qty)
    {
        return RejectReason::QTY_OUT_OF_RANGE;
    }
    if (qty % instrument.lot_size != 0)
    {
        return RejectReason::BAD_QTY_LOT;
    }
    return RejectReason::NONE;
}

auto Engine::fillable_qty(const Book& book, const RestingOrder& order, bool is_market) const -> Qty
{
    auto stp = book.instrument.stp;
    return on_side(
        book, opposite(order.side),
        [&](const auto& levels) -> Qty
        {
            Qty total = 0;
            for (const auto& [price, queue] : levels)
            {
                if (!is_market && !crosses(order.side, order.price, price))
                {
                    break;
                }
                for (const auto& passive : queue)
                {
                    bool own = passive.trader == order.trader;
                    if (own && stp == SelfTradePrevention::CANCEL_AGGRESSOR)
                    {
                        return total;
                    }
                    if (!own || stp == SelfTradePrevention::NONE)
                    {
                        total += passive.leaves;
                    }
                    if (total >= order.leaves)
                    {
                        return total;
                    }
                }
            }
            return total;
        });
}

auto Engine::match(Book& book, RestingOrder& order, bool is_market, Ns now, Output& out) -> bool
{
    auto instrument = book.instrument.id;
    auto stp = book.instrument.stp;
    return on_side(
        book, opposite(order.side),
        [&](auto& levels) -> bool
        {
            while (order.leaves > 0 && !levels.empty())
            {
                auto level = levels.begin();
                Price price = level->first;
                if (!is_market && !crosses(order.side, order.price, price))
                {
                    break;
                }
                auto& passive = level->second.front();
                if (passive.trader == order.trader && stp != SelfTradePrevention::NONE)
                {
                    if (stp == SelfTradePrevention::CANCEL_AGGRESSOR)
                    {
                        out.execs.push_back(
                            cancelled(order, instrument, CancelReason::SELF_TRADE, now));
                        return false;
                    }
                    auto gone = remove(m_orders.at(passive.id));
                    out.execs.push_back(cancelled(gone, instrument, CancelReason::SELF_TRADE, now));
                    out.md.push_back(book_update(MdType::DELETE, gone, instrument, now));
                    continue;
                }

                Qty qty = std::min(order.leaves, passive.leaves);
                TradeId trade_id = m_next_trade_id++;
                order.leaves -= qty;
                order.cum += qty;
                passive.leaves -= qty;
                passive.cum += qty;
                book.reference_price = price;
                out.execs.push_back(traded(order, instrument, price, qty, trade_id, true, now));
                out.execs.push_back(traded(passive, instrument, price, qty, trade_id, false, now));
                out.md.push_back({
                    .type = MdType::TRADE,
                    .instrument = instrument,
                    .order_id = passive.id,
                    .side = order.side,
                    .price = price,
                    .qty = qty,
                    .trade_id = trade_id,
                    .time = now,
                });
                if (passive.leaves > 0)
                {
                    out.md.push_back(book_update(MdType::MODIFY, passive, instrument, now));
                    continue;
                }
                auto gone = remove(m_orders.at(passive.id));
                out.md.push_back(book_update(MdType::DELETE, gone, instrument, now));
            }
            return true;
        });
}

void Engine::rest(Book& book, RestingOrder order, Ns now, Output& out)
{
    on_side(
        book, order.side,
        [&](auto& levels)
        {
            auto& queue = levels[order.price];
            auto it = queue.insert(queue.end(), order);
            m_orders[order.id] = Location{
                .instrument = book.instrument.id,
                .side = order.side,
                .price = order.price,
                .it = it,
            };
        });
    out.md.push_back(book_update(MdType::ADD, order, book.instrument.id, now));
}

auto Engine::remove(Location location) -> RestingOrder
{
    auto& book = m_books.at(location.instrument);
    return on_side(
        book, location.side,
        [&](auto& levels)
        {
            auto level = levels.find(location.price);
            RestingOrder gone = *location.it;
            level->second.erase(location.it);
            if (level->second.empty())
            {
                levels.erase(level);
            }
            m_orders.erase(gone.id);
            return gone;
        });
}

}  // namespace mirage
