#include "mirage/engine.hpp"

#include <algorithm>
#include <cstdlib>
#include <tuple>
#include <utility>

#include "mirage/detail/overloaded.hpp"

namespace mirage
{

namespace
{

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

auto status_update(InstrumentId instrument, TradingStatus status, Ns now) -> MdUpdate
{
    return {.type = MdType::STATUS, .instrument = instrument, .status = status, .time = now};
}

auto tick_at(const Instrument& instrument, Price price) noexcept -> Price
{
    if (instrument.tick_table.empty())
    {
        return 1;
    }
    Price tick = instrument.tick_table.front().tick;
    for (const auto& band : instrument.tick_table)
    {
        if (band.from > price)
        {
            break;
        }
        tick = band.tick;
    }
    return tick;
}

auto outside(const PriceLimit& limit, std::optional<Price> centre, Price price) noexcept -> bool
{
    if (limit.bps <= 0 || !centre)
    {
        return false;
    }
    // compared without dividing, so a small price never rounds the band down to zero
    return std::abs(price - *centre) * 10'000 > std::abs(*centre) * limit.bps;
}

auto total_leaves(const auto& queue) -> Qty
{
    Qty total = 0;
    for (const auto& order : queue)
    {
        total += order.leaves;
    }
    return total;
}

// the one price that trades the most; ties go to the smaller imbalance, then the price nearest
// `reference`, then the lower price
template <typename Bids, typename Asks>
auto uncross_price(const Bids& bids, const Asks& asks, std::optional<Price> reference)
    -> std::optional<Price>
{
    // compared as a tuple, so smaller is better: most volume first
    std::optional<std::tuple<Qty, Qty, Price, Price>> best;
    auto consider = [&](Price price)
    {
        Qty buy = 0;
        Qty sell = 0;
        for (const auto& [level, queue] : bids)
        {
            if (level < price)
            {
                break;
            }
            buy += total_leaves(queue);
        }
        for (const auto& [level, queue] : asks)
        {
            if (level > price)
            {
                break;
            }
            sell += total_leaves(queue);
        }
        Qty volume = std::min(buy, sell);
        if (volume == 0)
        {
            return;
        }
        Price distance = reference ? std::abs(price - *reference) : 0;
        auto candidate = std::tuple{-volume, std::abs(buy - sell), distance, price};
        if (!best || candidate < *best)
        {
            best = candidate;
        }
    };
    for (const auto& [price, queue] : bids)
    {
        consider(price);
    }
    for (const auto& [price, queue] : asks)
    {
        consider(price);
    }
    if (!best)
    {
        return std::nullopt;
    }
    return std::get<3>(*best);
}

}  // namespace

Engine::Engine(const std::vector<Instrument>& instruments)
{
    for (const auto& instrument : instruments)
    {
        Book book{
            .instrument = instrument,
            .status = instrument.initial_status,
            .reference_price = instrument.reference_price,
            .pending = instrument.schedule,
        };
        std::ranges::stable_sort(book.pending, {}, &PhaseChange::at);
        m_books.emplace(instrument.id, std::move(book));
    }
}

auto Engine::handle(const Request& request, Ns now) -> Output
{
    auto out = advance(now);
    std::visit(
        detail::Overloaded{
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

auto Engine::advance(Ns now) -> Output
{
    Output out;
    for (auto& [id, book] : m_books)
    {
        while (!book.pending.empty() && book.pending.front().at <= now)
        {
            auto change = book.pending.front();
            book.pending.erase(book.pending.begin());
            change_status(book, change.status, change.at, out);
        }
    }
    return out;
}

auto Engine::set_status(InstrumentId instrument, TradingStatus status, Ns now) -> Output
{
    Output out;
    auto found = m_books.find(instrument);
    if (found != m_books.end())
    {
        change_status(found->second, status, now, out);
    }
    return out;
}

auto Engine::clear_book(InstrumentId instrument, Ns now) -> Output
{
    Output out;
    auto found = m_books.find(instrument);
    if (found != m_books.end())
    {
        pull_all(found->second, CancelReason::EXCHANGE, now, out);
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
    if (book.status == TradingStatus::CLOSED || book.status == TradingStatus::HALTED)
    {
        return rejected(RejectReason::MARKET_CLOSED);
    }
    bool in_auction = book.status == TradingStatus::AUCTION;
    if (is_market && (!book.instrument.allow_market || request.post_only))
    {
        return rejected(RejectReason::ORDER_TYPE_NOT_ALLOWED);
    }
    // shortcut: no market or IOC/FOK orders in auctions; add market-on-open when a venue needs it
    if (in_auction && (is_market || request.tif != TimeInForce::DAY))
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
    if (request.post_only && !in_auction)
    {
        auto best_opposite = best(request.instrument, opposite(request.side));
        if (best_opposite && crosses(request.side, request.price, *best_opposite))
        {
            return rejected(RejectReason::POST_ONLY_WOULD_CROSS);
        }
    }

    order.id = m_next_order_id++;
    out.execs.push_back(report(order, request.instrument, ExecType::NEW, now));
    if (in_auction)
    {
        rest(book, order, now, out);
        return;
    }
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
    if (book.status == TradingStatus::CLOSED || book.status == TradingStatus::HALTED)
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
    bool alive = book.status == TradingStatus::AUCTION || match(book, moved, false, now, out);
    if (alive && moved.leaves > 0)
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
    if (price < instrument.min_price || price > instrument.max_price)
    {
        return RejectReason::PRICE_OUT_OF_BAND;
    }
    if (price % tick_at(instrument, price) != 0)
    {
        return RejectReason::BAD_PRICE_TICK;
    }
    auto last = book.last_price ? book.last_price : book.reference_price;
    bool rejects = (instrument.static_limit.action == LimitAction::REJECT &&
                    outside(instrument.static_limit, book.reference_price, price)) ||
                   (instrument.dynamic_limit.action == LimitAction::REJECT &&
                    outside(instrument.dynamic_limit, last, price));
    return rejects ? RejectReason::PRICE_OUT_OF_BAND : RejectReason::NONE;
}

auto Engine::broken_limit(const Book& book, std::optional<Price> last_price, Price price) const
    -> const PriceLimit*
{
    const auto& instrument = book.instrument;
    if (outside(instrument.static_limit, book.reference_price, price))
    {
        return &instrument.static_limit;
    }
    if (outside(instrument.dynamic_limit, last_price ? last_price : book.reference_price, price))
    {
        return &instrument.dynamic_limit;
    }
    return nullptr;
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
                if ((!is_market && !crosses(order.side, order.price, price)) ||
                    broken_limit(book, book.last_price, price))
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
    auto last_before = book.last_price;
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

                if (auto limit = broken_limit(book, last_before, price))
                {
                    if (limit->action != LimitAction::REJECT)
                    {
                        on_limit_broken(book, *limit, now, out);
                    }
                    break;
                }

                Qty qty = std::min(order.leaves, passive.leaves);
                TradeId trade_id = m_next_trade_id++;
                order.leaves -= qty;
                order.cum += qty;
                passive.leaves -= qty;
                passive.cum += qty;
                book.last_price = price;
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
                settle(book, passive, now, out);
            }
            return true;
        });
}

void Engine::uncross(Book& book, Ns now, Output& out)
{
    auto instrument = book.instrument.id;
    auto reference = book.last_price ? book.last_price : book.reference_price;
    auto price = uncross_price(book.bids, book.asks, reference);
    if (!price)
    {
        return;
    }
    // shortcut: self-trade prevention is not applied in auctions
    auto& bids = book.bids;
    auto& asks = book.asks;
    while (!bids.empty() && !asks.empty() && bids.begin()->first >= *price &&
           asks.begin()->first <= *price)
    {
        auto& buy = bids.begin()->second.front();
        auto& sell = asks.begin()->second.front();
        Qty qty = std::min(buy.leaves, sell.leaves);
        TradeId trade_id = m_next_trade_id++;
        buy.leaves -= qty;
        buy.cum += qty;
        sell.leaves -= qty;
        sell.cum += qty;
        out.execs.push_back(traded(buy, instrument, *price, qty, trade_id, false, now));
        out.execs.push_back(traded(sell, instrument, *price, qty, trade_id, false, now));
        out.md.push_back({
            .type = MdType::TRADE,
            .instrument = instrument,
            .price = *price,
            .qty = qty,
            .trade_id = trade_id,
            .time = now,
        });
        settle(book, buy, now, out);
        settle(book, sell, now, out);
    }
    book.reference_price = price;
    book.last_price = price;
}

void Engine::settle(Book& book, RestingOrder& resting, Ns now, Output& out)
{
    auto instrument = book.instrument.id;
    if (resting.leaves > 0)
    {
        out.md.push_back(book_update(MdType::MODIFY, resting, instrument, now));
        return;
    }
    auto gone = remove(m_orders.at(resting.id));
    out.md.push_back(book_update(MdType::DELETE, gone, instrument, now));
}

void Engine::change_status(Book& book, TradingStatus status, Ns now, Output& out)
{
    if (book.status == TradingStatus::AUCTION && status != TradingStatus::AUCTION)
    {
        uncross(book, now, out);
    }
    if (status == TradingStatus::CLOSED)
    {
        pull_all(book, CancelReason::EXPIRED, now, out);
    }
    book.status = status;
    out.md.push_back(status_update(book.instrument.id, status, now));
}

void Engine::on_limit_broken(Book& book, const PriceLimit& limit, Ns now, Output& out)
{
    auto status =
        limit.action == LimitAction::HALT ? TradingStatus::HALTED : TradingStatus::AUCTION;
    change_status(book, status, now, out);
    if (limit.duration <= 0)
    {
        return;
    }
    // shortcut: always resumes CONTINUOUS, even if the schedule moved on during the pause
    PhaseChange resume{.at = now + limit.duration, .status = TradingStatus::CONTINUOUS};
    auto at = std::ranges::upper_bound(book.pending, resume.at, {}, &PhaseChange::at);
    book.pending.insert(at, resume);
}

void Engine::pull_all(Book& book, CancelReason reason, Ns now, Output& out)
{
    auto instrument = book.instrument.id;
    for (const auto& order : orders(instrument))
    {
        auto gone = remove(m_orders.at(order.id));
        out.execs.push_back(cancelled(gone, instrument, reason, now));
        out.md.push_back(book_update(MdType::DELETE, gone, instrument, now));
    }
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
