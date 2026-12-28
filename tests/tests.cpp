#include <algorithm>
#include <cassert>
#include <format>
#include <fstream>
#include <print>
#include <ranges>
#include <source_location>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "mirage/engine.hpp"
#include "mirage/exchange.hpp"
#include "mirage/feed.hpp"
#include "mirage/fix/gateway.hpp"
#include "mirage/fix/message.hpp"
#include "mirage/fix/session.hpp"
#include "mirage/venue.hpp"

using namespace mirage;

namespace
{

// readable text for anything a test compares: enums, ranges, optionals, numbers
template <typename T>
auto show(const T& value) -> std::string
{
    if constexpr (std::is_convertible_v<T, std::string_view>)
    {
        return std::format("\"{}\"", std::string_view(value));
    }
    else if constexpr (std::is_enum_v<T>)
    {
        return std::to_string(std::to_underlying(value));
    }
    else if constexpr (requires { value.has_value(); })
    {
        return value ? show(*value) : "none";
    }
    else if constexpr (std::ranges::range<T>)
    {
        std::string text = "[";
        for (const auto& item : value)
        {
            text += show(item) + " ";
        }
        return text + "]";
    }
    else
    {
        return std::format("{}", value);
    }
}

template <typename T>
void expect(
    const T& got, const T& want, std::source_location where = std::source_location::current())
{
    if (got != want)
    {
        std::println(stderr, "line {}: want {} got {}", where.line(), show(want), show(got));
        assert(false);
    }
}

constexpr InstrumentId ES = 1;
constexpr TraderId ALICE = 1;
constexpr TraderId BOB = 2;

auto es_engine(Instrument overrides = {}) -> Engine
{
    overrides.id = ES;
    overrides.symbol = "ESZ6";
    overrides.tick_table = {{.tick = 25}};
    return Engine({overrides});
}

auto limit(TraderId trader, Side side, Price price, Qty qty, TimeInForce tif = TimeInForce::DAY)
    -> Request
{
    return NewOrder{
        .trader = trader,
        .client_order_id = 100,
        .instrument = ES,
        .side = side,
        .tif = tif,
        .price = price,
        .qty = qty,
    };
}

auto types(const Output& out) -> std::vector<ExecType>
{
    std::vector<ExecType> result;
    for (const auto& e : out.execs)
    {
        result.push_back(e.type);
    }
    return result;
}

auto order_id(const Output& out) -> OrderId
{
    return out.execs.front().order_id;
}

}  // namespace

static auto statuses(const Output& out) -> std::vector<TradingStatus>
{
    std::vector<TradingStatus> result;
    for (const auto& md : out.md)
    {
        if (md.type == MdType::STATUS)
        {
            result.push_back(md.status);
        }
    }
    return result;
}

static auto trade_prices(const Output& out) -> std::vector<Price>
{
    std::vector<Price> result;
    for (const auto& md : out.md)
    {
        if (md.type == MdType::TRADE)
        {
            result.push_back(md.price);
        }
    }
    return result;
}

static void rules_tests()
{
    using enum ExecType;
    constexpr TraderId CAROL = 3;

    // tick table: the tick depends on the price band the order falls in
    {
        Engine engine({{
            .id = ES,
            .tick_table = {{.from = 0, .tick = 5}, {.from = 10'000, .tick = 10}},
        }});
        auto reason = [&](Price price)
        {
            return engine.handle(limit(ALICE, Side::BUY, price, 1), 0).execs[0].reject_reason;
        };
        expect(reason(9995), RejectReason::NONE);
        expect(reason(10'005), RejectReason::BAD_PRICE_TICK);
        expect(reason(10'010), RejectReason::NONE);
    }

    // schedule: closed, opening auction, continuous, then close expires resting orders
    {
        auto engine = es_engine({
            .initial_status = TradingStatus::CLOSED,
            .schedule =
                {
                    {.at = 100, .status = TradingStatus::AUCTION},
                    {.at = 200, .status = TradingStatus::CONTINUOUS},
                    {.at = 300, .status = TradingStatus::CLOSED},
                },
        });
        expect(
            engine.handle(limit(ALICE, Side::BUY, 5025, 10), 50).execs[0].reject_reason,
            RejectReason::MARKET_CLOSED);

        // crossing orders rest during the auction instead of trading
        expect(statuses(engine.advance(100)), {TradingStatus::AUCTION});
        expect(types(engine.handle(limit(ALICE, Side::BUY, 5025, 10), 150)), {NEW});
        expect(types(engine.handle(limit(BOB, Side::SELL, 5000, 4), 151)), {NEW});
        expect(types(engine.handle(limit(CAROL, Side::SELL, 5025, 4), 152)), {NEW});
        expect(engine.orders(ES).size(), std::size_t{3});

        // 5025 trades 8 lots, 5000 only 4, so the auction prints at 5025
        auto open = engine.advance(200);
        expect(trade_prices(open), {5025, 5025});
        expect(statuses(open), {TradingStatus::CONTINUOUS});
        expect(open.execs[0].aggressor, false);
        auto left = engine.orders(ES);
        expect(left.size(), std::size_t{1});
        expect(left[0].leaves, Qty{2});

        auto close = engine.advance(300);
        expect(types(close), {CANCELED});
        expect(close.execs[0].cancel_reason, CancelReason::EXPIRED);
        expect(engine.orders(ES).empty(), true);
    }

    // an order arriving after a scheduled change sees the new phase without advance()
    {
        auto engine = es_engine({.schedule = {{.at = 100, .status = TradingStatus::HALTED}}});
        auto out = engine.handle(limit(ALICE, Side::BUY, 5000, 1), 150);
        expect(statuses(out), {TradingStatus::HALTED});
        expect(out.execs[0].reject_reason, RejectReason::MARKET_CLOSED);
    }

    // auctions take only day limit orders
    {
        auto engine = es_engine({.initial_status = TradingStatus::AUCTION});
        expect(
            engine.handle(NewOrder{.instrument = ES, .type = OrderType::MARKET, .qty = 1}, 0)
                .execs[0]
                .reject_reason,
            RejectReason::ORDER_TYPE_NOT_ALLOWED);
        expect(
            engine.handle(limit(ALICE, Side::BUY, 5000, 1, TimeInForce::IOC), 0)
                .execs[0]
                .reject_reason,
            RejectReason::ORDER_TYPE_NOT_ALLOWED);
    }

    // same volume and imbalance at two prices: the one nearer the reference price wins
    {
        auto run = [](Price reference)
        {
            auto engine =
                es_engine({.reference_price = reference, .initial_status = TradingStatus::AUCTION});
            engine.handle(limit(ALICE, Side::BUY, 5050, 5), 0);
            engine.handle(limit(BOB, Side::SELL, 5000, 5), 0);
            return trade_prices(engine.set_status(ES, TradingStatus::CONTINUOUS, 1));
        };
        expect(run(5040), {5050});
        expect(run(5010), {5000});
    }

    // an auction with nothing crossing just changes phase
    {
        auto engine = es_engine({.initial_status = TradingStatus::AUCTION});
        engine.handle(limit(ALICE, Side::BUY, 4975, 5), 0);
        engine.handle(limit(BOB, Side::SELL, 5000, 5), 0);
        auto out = engine.set_status(ES, TradingStatus::CONTINUOUS, 1);
        expect(trade_prices(out), {});
        expect(engine.orders(ES).size(), std::size_t{2});
    }

    // dynamic collar: a trade too far from the last price stops matching and starts a timed auction
    {
        auto engine = es_engine({
            .reference_price = 5000,
            .dynamic_limit = {.bps = 100, .action = LimitAction::AUCTION, .duration = 1000},
        });
        engine.handle(limit(BOB, Side::SELL, 5000, 1), 0);
        engine.handle(limit(BOB, Side::SELL, 5100, 1), 0);
        auto out = engine.handle(limit(ALICE, Side::BUY, 5100, 2), 10);
        expect(types(out), {NEW, TRADE, TRADE});
        expect(statuses(out), {TradingStatus::AUCTION});
        expect(engine.status(ES), std::optional{TradingStatus::AUCTION});
        // ALICE's remaining lot rests and meets BOB's 5100 in the uncross
        auto resumed = engine.advance(1010);
        expect(trade_prices(resumed), {5100});
        expect(statuses(resumed), {TradingStatus::CONTINUOUS});
        expect(engine.orders(ES).empty(), true);
    }

    // a FOK that would break the collar is cancelled without triggering it
    {
        auto engine = es_engine({
            .reference_price = 5000,
            .dynamic_limit = {.bps = 100, .action = LimitAction::AUCTION},
        });
        engine.handle(limit(BOB, Side::SELL, 5000, 1), 0);
        engine.handle(limit(BOB, Side::SELL, 5100, 1), 0);
        auto out = engine.handle(limit(ALICE, Side::BUY, 5100, 2, TimeInForce::FOK), 1);
        expect(types(out), {NEW, CANCELED});
        expect(engine.status(ES), std::optional{TradingStatus::CONTINUOUS});
    }

    // halt action: IOC remainder is cancelled, trading resumes after the halt
    {
        auto engine = es_engine({
            .reference_price = 5000,
            .static_limit = {.bps = 100, .action = LimitAction::HALT, .duration = 500},
        });
        engine.handle(limit(BOB, Side::SELL, 5000, 1), 0);
        engine.handle(limit(BOB, Side::SELL, 5050, 1), 0);
        engine.handle(limit(BOB, Side::SELL, 5075, 1), 0);
        auto out = engine.handle(limit(ALICE, Side::BUY, 5075, 3, TimeInForce::IOC), 1);
        expect(types(out), {NEW, TRADE, TRADE, TRADE, TRADE, CANCELED});
        expect(statuses(out), {TradingStatus::HALTED});
        expect(statuses(engine.advance(501)), {TradingStatus::CONTINUOUS});
    }
}

static void engine_tests()
{
    using enum ExecType;

    // a resting order is acked and shows up as ADD
    {
        auto engine = es_engine();
        auto out = engine.handle(limit(ALICE, Side::BUY, 5000, 10), 0);
        expect(types(out), {NEW});
        expect(out.md.size(), std::size_t{1});
        expect(out.md[0].type, MdType::ADD);
        expect(engine.best(ES, Side::BUY), std::optional<Price>{5000});
    }

    // price-time priority: better price first, then earlier order at the same price
    {
        auto engine = es_engine();
        auto first = order_id(engine.handle(limit(ALICE, Side::SELL, 5025, 5), 0));
        auto second = order_id(engine.handle(limit(BOB, Side::SELL, 5025, 5), 1));
        auto better = order_id(engine.handle(limit(BOB, Side::SELL, 5000, 5), 2));
        auto out = engine.handle(limit(3, Side::BUY, 5025, 7), 3);
        expect(types(out), {NEW, TRADE, TRADE, TRADE, TRADE});
        expect(out.execs[2].order_id, better);
        expect(out.execs[2].last_price, Price{5000});
        expect(out.execs[4].order_id, first);
        expect(out.execs[4].last_qty, Qty{2});
        expect(out.execs[4].leaves_qty, Qty{3});
        auto left = engine.orders(ES);
        expect(left.size(), std::size_t{2});
        expect(left[0].id, first);
        expect(left[1].id, second);
    }

    // IOC trades what it can and cancels the rest
    {
        auto engine = es_engine();
        engine.handle(limit(ALICE, Side::SELL, 5000, 3), 0);
        auto out = engine.handle(limit(BOB, Side::BUY, 5000, 10, TimeInForce::IOC), 1);
        expect(types(out), {NEW, TRADE, TRADE, CANCELED});
        expect(out.execs.back().cancel_reason, CancelReason::UNFILLED);
        expect(engine.orders(ES).empty(), true);
    }

    // FOK that cannot fill completely never trades
    {
        auto engine = es_engine();
        engine.handle(limit(ALICE, Side::SELL, 5000, 3), 0);
        auto out = engine.handle(limit(BOB, Side::BUY, 5000, 10, TimeInForce::FOK), 1);
        expect(types(out), {NEW, CANCELED});
        expect(engine.orders(ES).size(), std::size_t{1});
        auto full = engine.handle(limit(BOB, Side::BUY, 5000, 3, TimeInForce::FOK), 2);
        expect(types(full), {NEW, TRADE, TRADE});
    }

    // market order into an empty book is cancelled, not rested
    {
        auto engine = es_engine();
        auto out = engine.handle(
            NewOrder{.trader = ALICE, .instrument = ES, .type = OrderType::MARKET, .qty = 1}, 0);
        expect(types(out), {NEW, CANCELED});
        expect(engine.orders(ES).empty(), true);
    }

    // post-only that would cross is rejected
    {
        auto engine = es_engine();
        engine.handle(limit(ALICE, Side::SELL, 5000, 1), 0);
        auto out = engine.handle(
            NewOrder{
                .trader = BOB,
                .instrument = ES,
                .side = Side::BUY,
                .price = 5000,
                .qty = 1,
                .post_only = true},
            1);
        expect(types(out), {REJECTED});
        expect(out.execs[0].reject_reason, RejectReason::POST_ONLY_WOULD_CROSS);
    }

    // venue rules: tick, lot, quantity range, price band, unknown instrument
    {
        auto engine = es_engine(
            {.lot_size = 2,
             .max_qty = 100,
             .reference_price = 5000,
             .static_limit = {.bps = 1000}});
        auto reason = [&](Request r)
        {
            return engine.handle(r, 0).execs[0].reject_reason;
        };
        expect(reason(limit(ALICE, Side::BUY, 5010, 2)), RejectReason::BAD_PRICE_TICK);
        expect(reason(limit(ALICE, Side::BUY, 5000, 3)), RejectReason::BAD_QTY_LOT);
        expect(reason(limit(ALICE, Side::BUY, 5000, 200)), RejectReason::QTY_OUT_OF_RANGE);
        expect(reason(limit(ALICE, Side::BUY, 5525, 2)), RejectReason::PRICE_OUT_OF_BAND);
        expect(reason(NewOrder{.instrument = 9, .qty = 1}), RejectReason::UNKNOWN_INSTRUMENT);
        expect(reason(limit(ALICE, Side::BUY, 5500, 2)), RejectReason::NONE);
    }

    // halted: new orders rejected, cancels still work
    {
        auto engine = es_engine();
        auto id = order_id(engine.handle(limit(ALICE, Side::BUY, 5000, 1), 0));
        auto status = engine.set_status(ES, TradingStatus::HALTED, 1);
        expect(status.md[0].type, MdType::STATUS);
        expect(
            engine.handle(limit(BOB, Side::SELL, 5000, 1), 2).execs[0].reject_reason,
            RejectReason::MARKET_CLOSED);
        auto out = engine.handle(CancelOrder{.trader = ALICE, .order_id = id}, 3);
        expect(types(out), {CANCELED});
        expect(out.execs[0].cancel_reason, CancelReason::REQUESTED);
    }

    // cancel of someone else's or an unknown order is refused
    {
        auto engine = es_engine();
        auto id = order_id(engine.handle(limit(ALICE, Side::BUY, 5000, 1), 0));
        expect(
            types(engine.handle(CancelOrder{.trader = BOB, .order_id = id}, 1)), {CANCEL_REJECTED});
        expect(
            types(engine.handle(CancelOrder{.trader = ALICE, .order_id = 999}, 1)),
            {CANCEL_REJECTED});
    }

    // replace: smaller size keeps priority, a new price loses it
    {
        auto engine = es_engine();
        auto a = order_id(engine.handle(limit(ALICE, Side::BUY, 5000, 10), 0));
        auto b = order_id(engine.handle(limit(BOB, Side::BUY, 5000, 10), 1));
        auto shrink =
            engine.handle(ReplaceOrder{.trader = ALICE, .order_id = a, .price = 5000, .qty = 4}, 2);
        expect(types(shrink), {REPLACED});
        expect(shrink.md[0].type, MdType::MODIFY);
        expect(engine.orders(ES)[0].id, a);
        auto grow = engine.handle(
            ReplaceOrder{.trader = ALICE, .order_id = a, .price = 5000, .qty = 20}, 3);
        expect(types(grow), {REPLACED});
        expect(engine.orders(ES)[0].id, b);
        expect(engine.orders(ES)[1].leaves, Qty{20});
    }

    // replace to a crossing price trades as the aggressor
    {
        auto engine = es_engine();
        engine.handle(limit(ALICE, Side::SELL, 5025, 2), 0);
        auto id = order_id(engine.handle(limit(BOB, Side::BUY, 5000, 5), 1));
        auto out =
            engine.handle(ReplaceOrder{.trader = BOB, .order_id = id, .price = 5025, .qty = 5}, 2);
        expect(types(out), {REPLACED, TRADE, TRADE});
        expect(engine.best(ES, Side::BUY), std::optional<Price>{5025});
        expect(engine.orders(ES)[0].leaves, Qty{3});
    }

    // STP cancel-resting removes our own order and keeps matching behind it
    {
        auto engine = es_engine();
        engine.handle(limit(ALICE, Side::SELL, 5000, 5), 0);
        engine.handle(limit(BOB, Side::SELL, 5000, 5), 1);
        auto out = engine.handle(limit(ALICE, Side::BUY, 5000, 5), 2);
        expect(types(out), {NEW, CANCELED, TRADE, TRADE});
        expect(out.execs[1].cancel_reason, CancelReason::SELF_TRADE);
        expect(out.execs[3].trader, BOB);
    }

    // STP cancel-aggressor cancels the incoming order instead
    {
        auto engine = es_engine({.stp = SelfTradePrevention::CANCEL_AGGRESSOR});
        engine.handle(limit(ALICE, Side::SELL, 5000, 5), 0);
        auto out = engine.handle(limit(ALICE, Side::BUY, 5000, 5), 1);
        expect(types(out), {NEW, CANCELED});
        expect(engine.orders(ES).size(), std::size_t{1});
    }

    // backdoor: reject_next forces rejects, inject bypasses them, clear_book pulls everything
    {
        auto engine = es_engine();
        engine.reject_next(2, RejectReason::RATE_LIMIT);
        expect(
            engine.handle(limit(ALICE, Side::BUY, 5000, 1), 0).execs[0].reject_reason,
            RejectReason::RATE_LIMIT);
        expect(types(engine.inject(std::get<NewOrder>(limit(BOB, Side::BUY, 4975, 1)), 0)), {NEW});
        expect(
            engine.handle(limit(ALICE, Side::BUY, 5000, 1), 0).execs[0].reject_reason,
            RejectReason::RATE_LIMIT);
        expect(types(engine.handle(limit(ALICE, Side::BUY, 5000, 1), 0)), {NEW});
        auto cleared = engine.clear_book(ES, 1);
        expect(types(cleared), {CANCELED, CANCELED});
        expect(cleared.execs[0].cancel_reason, CancelReason::EXCHANGE);
        expect(engine.orders(ES).empty(), true);
    }
}

static auto seqs(const std::vector<Packet>& packets) -> std::vector<SeqNum>
{
    std::vector<SeqNum> result;
    for (const auto& p : packets)
    {
        result.push_back(p.seq);
    }
    return result;
}

static auto one_update() -> std::vector<MdUpdate>
{
    return {MdUpdate{.type = MdType::ADD, .instrument = ES}};
}

static void feed_tests()
{
    // clean feed: one packet per publish, consecutive sequence numbers, nothing for empty input
    {
        Feed feed;
        expect(seqs(feed.publish(one_update(), 0)), {1});
        expect(seqs(feed.publish({}, 0)), {});
        expect(seqs(feed.publish(one_update(), 0)), {2});
    }

    // dropped packets still consume a sequence number, so the receiver sees a gap
    {
        Feed feed;
        feed.drop_next(2);
        expect(seqs(feed.publish(one_update(), 0)), {});
        expect(seqs(feed.publish(one_update(), 0)), {});
        expect(seqs(feed.publish(one_update(), 0)), {3});
    }

    // certain reorder: every other packet is held and sent after its successor
    {
        Feed feed;
        feed.set_faults({.reorder = 1});
        expect(seqs(feed.publish(one_update(), 0)), {});
        expect(seqs(feed.publish(one_update(), 0)), {2, 1});
        expect(seqs(feed.publish(one_update(), 0)), {});
        expect(seqs(feed.publish(one_update(), 0)), {4, 3});
    }

    // certain duplicate sends each packet twice
    {
        Feed feed;
        feed.set_faults({.duplicate = 1});
        expect(seqs(feed.publish(one_update(), 0)), {1, 1});
    }

    // pause holds sequenced packets and resume bursts them in order
    {
        Feed feed;
        feed.pause();
        expect(seqs(feed.publish(one_update(), 0)), {});
        expect(seqs(feed.publish(one_update(), 0)), {});
        expect(seqs(feed.resume()), {1, 2});
        expect(seqs(feed.publish(one_update(), 0)), {3});
    }

    // random faults are deterministic for a seed
    {
        auto run = [](std::uint64_t seed)
        {
            Feed feed(seed);
            feed.set_faults({.drop = 0.2, .duplicate = 0.2, .reorder = 0.2});
            std::vector<SeqNum> all;
            for (int i = 0; i < 200; ++i)
            {
                auto sent = seqs(feed.publish(one_update(), i));
                all.insert(all.end(), sent.begin(), sent.end());
            }
            return all;
        };
        expect(run(7), run(7));
        expect(run(7) != run(8), true);
    }
}

static void exchange_tests()
{
    auto make = []
    {
        return Exchange{
            .engine = Engine({{.id = ES, .symbol = "ESZ6", .tick_table = {{.tick = 25}}}})};
    };

    // a trade reaches both traders and goes out as one sequenced packet
    {
        auto exchange = make();
        submit(exchange, limit(ALICE, Side::SELL, 5000, 1), 0);
        auto d = submit(exchange, limit(BOB, Side::BUY, 5000, 1), 1);
        expect(d.execs.size(), std::size_t{3});
        expect(seqs(d.packets), {2});
        expect(d.packets[0].updates[0].type, MdType::TRADE);
    }

    // snapshot carries the book and the last sequence number for recovery after a gap
    {
        auto exchange = make();
        control(exchange, backdoor::DropPackets{.count = 1}, 0);
        expect(seqs(submit(exchange, limit(ALICE, Side::BUY, 5000, 1), 0).packets), {});
        auto snap = snapshot(exchange, ES);
        expect(snap.seq, SeqNum{1});
        expect(snap.orders.size(), std::size_t{1});
        expect(snap.orders[0].price, Price{5000});
    }

    // backdoor: halt publishes status, blocks trading, resume reopens
    {
        auto exchange = make();
        auto halted = control(
            exchange, backdoor::SetStatus{.instrument = ES, .status = TradingStatus::HALTED}, 0);
        expect(halted.packets[0].updates[0].status, TradingStatus::HALTED);
        expect(
            submit(exchange, limit(ALICE, Side::BUY, 5000, 1), 1).execs[0].reject_reason,
            RejectReason::MARKET_CLOSED);
        control(
            exchange, backdoor::SetStatus{.instrument = ES, .status = TradingStatus::CONTINUOUS},
            2);
        expect(submit(exchange, limit(ALICE, Side::BUY, 5000, 1), 3).execs[0].type, ExecType::NEW);
        expect(snapshot(exchange, ES).status, TradingStatus::CONTINUOUS);
    }

    // backdoor: inject as another trader, then clear the book
    {
        auto exchange = make();
        auto seeded = control(
            exchange,
            backdoor::InjectOrder{.order = std::get<NewOrder>(limit(BOB, Side::SELL, 5025, 10))},
            0);
        expect(seeded.execs[0].trader, BOB);
        expect(seqs(seeded.packets), {1});
        auto cleared = control(exchange, backdoor::ClearBook{.instrument = ES}, 1);
        expect(cleared.execs[0].cancel_reason, CancelReason::EXCHANGE);
        expect(snapshot(exchange, ES).orders.empty(), true);
    }

    // backdoor: stalled feed then burst
    {
        auto exchange = make();
        control(exchange, backdoor::PauseFeed{}, 0);
        expect(seqs(submit(exchange, limit(ALICE, Side::BUY, 5000, 1), 0).packets), {});
        expect(seqs(submit(exchange, limit(ALICE, Side::BUY, 4975, 1), 0).packets), {});
        expect(seqs(control(exchange, backdoor::ResumeFeed{}, 1).packets), {1, 2});
    }
}

static auto read_text(const std::string& path) -> std::string
{
    std::ifstream file(path);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

// the error a config produces, as "line: message", or "ok"
static auto config_error(std::string_view text) -> std::string
{
    auto venue = parse_venue(text, "test.toml");
    if (venue)
    {
        return "ok";
    }
    return std::format("{}: {}", venue.error().line, venue.error().message);
}

static void venue_tests()
{
    constexpr Ns hour = 3600 * 1'000'000'000LL;

    // the example pack loads; defaults fill in and instruments override them
    {
        auto venue =
            parse_venue(read_text(MIRAGE_SOURCE_DIR "/venues/example/venue.toml"), "venue.toml");
        if (!venue)
        {
            std::println(stderr, "{}: {}", venue.error().line, venue.error().message);
        }
        expect(venue.has_value(), true);
        expect(venue->name, std::string("example"));
        expect(venue->timezone, std::string("Europe/Paris"));
        expect(venue->seed, std::uint64_t{42});
        expect(venue->fix.has_value(), true);
        expect(venue->fix->port, 9878);
        expect(venue->fix->comp_id, std::string("MIRAGE"));
        expect(venue->instruments.size(), std::size_t{2});
        const auto& acme = venue->instruments[0];
        const auto& globex = venue->instruments[1];
        expect(acme.symbol, std::string("ACME"));
        expect(acme.tick_table.size(), std::size_t{3});
        expect(acme.tick_table[1].tick, Price{5});
        expect(acme.lot_size, Qty{1});
        expect(acme.price_decimals, 2);
        expect(acme.initial_status, TradingStatus::CLOSED);
        expect(acme.static_limit.action, LimitAction::AUCTION);
        expect(acme.static_limit.duration, Ns{300'000'000'000});
        expect(acme.schedule.size(), std::size_t{4});
        expect(acme.schedule[1].at, 9 * hour);
        expect(acme.schedule[1].status, TradingStatus::CONTINUOUS);
        expect(globex.lot_size, Qty{10});
        expect(globex.static_limit.action, LimitAction::REJECT);
        expect(globex.static_limit.bps, std::int64_t{1500});
        expect(globex.dynamic_limit.bps, std::int64_t{200});
    }

    // schedules move onto a day, and the engine follows them
    {
        auto venue = parse_venue(
            "[venue]\nname = \"x\"\n"
            "[[instrument]]\nid = 1\nsymbol = \"A\"\ninitial_status = \"closed\"\n"
            "schedule = [{ at = 09:00:00, status = \"continuous\" }]\n",
            "test.toml");
        expect(venue.has_value(), true);
        constexpr Ns day = 1'000 * hour;
        auto instruments = instruments_for_day(*venue, day);
        expect(instruments[0].schedule[0].at, day + 9 * hour);
        Engine engine(instruments);
        engine.advance(day + 9 * hour - 1);
        expect(engine.status(1), std::optional{TradingStatus::CLOSED});
        engine.advance(day + 9 * hour);
        expect(engine.status(1), std::optional{TradingStatus::CONTINUOUS});
    }

    constexpr std::string_view head = "[venue]\nname = \"x\"\n";

    // typos are errors, not silently ignored, and point at the right line
    expect(
        config_error(
            std::string(head) + "[[instrument]]\nid = 1\nsymbol = \"A\"\nstatik_limit = {}\n"),
        std::string("6: unknown key \"statik_limit\" in [[instrument]]"));
    expect(
        config_error(
            std::string(head) +
            "[defaults]\nsymbol = \"A\"\n[[instrument]]\nid = 1\nsymbol = \"A\"\n"),
        std::string("4: unknown key \"symbol\" in [defaults]"));
    expect(
        config_error(
            std::string(head) + "[[instrument]]\nid = 1\nsymbol = \"A\"\nstatic_limit = { bps = 1, "
                                "actoin = \"halt\" }\n"),
        std::string("6: unknown key \"actoin\" in static_limit"));

    // bad values say what is allowed
    expect(
        config_error(
            std::string(head) + "[[instrument]]\nid = 1\nsymbol = \"A\"\nstp = \"never\"\n"),
        std::string(
            "6: unknown stp \"never\"; use one of \"none\", \"cancel_resting\", "
            "\"cancel_aggressor\""));
    expect(
        config_error(
            std::string(head) + "[[instrument]]\nid = 1\nsymbol = \"A\"\nlot_size = \"10\"\n"),
        std::string("6: lot_size must be an integer"));
    expect(
        config_error(
            std::string(head) + "[[instrument]]\nid = 1\nsymbol = \"A\"\nschedule = [{ at = "
                                "\"09:00\", status = \"auction\" }]\n"),
        std::string("6: at must be a time of day like 09:00:00"));
    expect(
        config_error(
            std::string(head) + "[[instrument]]\nid = 1\nsymbol = \"A\"\ntick_table = [{ from = "
                                "100, tick = 5 }, { from = 0, tick = 1 }]\n"),
        std::string("6: tick_table must be sorted by from, lowest first"));
    expect(
        config_error(
            std::string(head) +
            "[[instrument]]\nid = 1\nsymbol = \"A\"\nmin_qty = 10\nmax_qty = 5\n"),
        std::string("3: lot_size and min_qty must be positive and min_qty at most max_qty"));

    // missing pieces and clashes
    expect(
        config_error(
            std::string(head) +
            "[[instrument]]\nid = 1\nsymbol = \"A\"\n[[instrument]]\nid = 1\nsymbol = \"B\"\n"),
        std::string("6: instrument id 1 is used twice"));
    expect(config_error(std::string(head)), std::string("1: add at least one [[instrument]]"));
    expect(
        config_error("[[instrument]]\nid = 1\nsymbol = \"A\"\n"),
        std::string("1: missing [venue] table"));
    expect(
        config_error(std::string(head) + "[[instrument]]\nsymbol = \"A\"\n"),
        std::string("3: instrument needs an id"));

    // TOML syntax errors come through with their position
    expect(config_error("[venue\nname = \"x\"\n").starts_with("1: "), true);
}

// FIX text with | for SOH, so tests stay readable
static auto soh(std::string text) -> std::string
{
    std::ranges::replace(text, '|', fix::SOH);
    return text;
}

static auto bars(std::string text) -> std::string
{
    std::ranges::replace(text, fix::SOH, '|');
    return text;
}

static void fix_message_tests()
{
    using namespace fix;

    // encode adds BodyLength and CheckSum; this is the classic example from the FIX spec family
    {
        Message heartbeat{
            .type = "0",
            .fields = {{49, "MIRAGE"}, {56, "CLIENT"}, {34, "1"}, {52, "20261229-09:00:00.000"}},
        };
        auto bytes = encode("FIX.4.4", heartbeat);
        expect(bars(bytes).starts_with("8=FIX.4.4|9=55|35=0|49=MIRAGE|"), true);
        auto frame = decode(bytes);
        expect(frame.status, FrameStatus::OK);
        expect(frame.consumed, bytes.size());
        expect(frame.begin_string, std::string("FIX.4.4"));
        expect(frame.message.type, std::string("0"));
        expect(find(frame.message, 56), std::optional<std::string_view>("CLIENT"));
        expect(find_int(frame.message, 34), std::optional<std::int64_t>(1));
        expect(find(frame.message, 999), std::optional<std::string_view>());
    }

    // a known-good message from outside: checksum computed by hand
    {
        auto bytes = soh("8=FIX.4.2|9=5|35=0|10=161|");
        expect(decode(bytes).status, FrameStatus::OK);
        expect(decode(soh("8=FIX.4.2|9=5|35=0|10=162|")).status, FrameStatus::GARBLED);
    }

    // partial input waits; two messages back to back are read one at a time
    {
        auto one = encode("FIX.4.4", {.type = "0"});
        auto two = encode("FIX.4.4", {.type = "1", .fields = {{112, "X"}}});
        auto stream = one + two;
        for (std::size_t n = 0; n < one.size(); ++n)
        {
            expect(decode(std::string_view(stream).substr(0, n)).status, FrameStatus::INCOMPLETE);
        }
        auto first = decode(stream);
        expect(first.consumed, one.size());
        auto second = decode(std::string_view(stream).substr(first.consumed));
        expect(second.message.type, std::string("1"));
    }

    // garbage is skipped up to the next message, which still decodes
    {
        auto good = encode("FIX.4.4", {.type = "0"});
        auto stream = "junk" + std::string(1, SOH) + good;
        auto frame = decode(stream);
        expect(frame.status, FrameStatus::GARBLED);
        expect(decode(std::string_view(stream).substr(frame.consumed)).status, FrameStatus::OK);
        // wrong body length and a missing 35 are garbage too
        expect(decode(soh("8=FIX.4.4|9=4|35=0|10=000|")).status, FrameStatus::GARBLED);
        expect(decode(soh("8=FIX.4.4|9=xx|35=0|10=000|")).status, FrameStatus::GARBLED);
    }

    // prices: exact both ways, extra zeros allowed, extra precision refused
    {
        expect(format_price(12505, 2), std::string("125.05"));
        expect(format_price(5, 2), std::string("0.05"));
        expect(format_price(-150, 2), std::string("-1.50"));
        expect(format_price(42, 0), std::string("42"));
        expect(parse_price("125.05", 2), std::optional<Price>(12505));
        expect(parse_price("125.050", 2), std::optional<Price>(12505));
        expect(parse_price("125", 2), std::optional<Price>(12500));
        expect(parse_price("-1.5", 2), std::optional<Price>(-150));
        expect(parse_price("125.051", 2), std::optional<Price>());
        expect(parse_price("12a", 2), std::optional<Price>());
        expect(parse_price("", 2), std::optional<Price>());
        expect(parse_price(".5", 2), std::optional<Price>());
    }

    // timestamps are UTC with milliseconds
    expect(format_time(1'767'000'000'123'000'000), std::string("20251229-09:20:00.123"));
}

// every message in some wire bytes
static auto decoded(std::string_view bytes) -> std::vector<fix::Message>
{
    std::vector<fix::Message> result;
    while (!bytes.empty())
    {
        auto frame = fix::decode(bytes);
        expect(frame.status, fix::FrameStatus::OK);
        result.push_back(frame.message);
        bytes.remove_prefix(frame.consumed);
    }
    return result;
}

static auto msg_types(const std::vector<fix::Message>& messages) -> std::vector<std::string>
{
    std::vector<std::string> result;
    for (const auto& m : messages)
    {
        result.push_back(m.type);
    }
    return result;
}

static auto seq_of(const fix::Message& m) -> std::int64_t
{
    return fix::find_int(m, 34).value_or(-1);
}

// a message as the client would send it
static auto from_client(std::string type, std::int64_t seq, std::vector<fix::Field> extra = {})
    -> fix::Message
{
    fix::Message m{
        .type = std::move(type),
        .fields = {{49, "CLIENT"}, {56, "MIRAGE"}, {34, std::to_string(seq)}}};
    m.fields.insert(m.fields.end(), extra.begin(), extra.end());
    return m;
}

static auto order_message(std::string id) -> fix::Message
{
    return {.type = "8", .fields = {{11, std::move(id)}}};
}

static void fix_session_tests()
{
    using namespace fix;
    constexpr Ns second = 1'000'000'000;
    auto logged_on = [](std::vector<Field> extra = {})
    {
        Session session("MIRAGE", "CLIENT");
        std::vector<Field> fields{{108, "30"}};
        fields.insert(fields.end(), extra.begin(), extra.end());
        session.logon(from_client("A", 1, fields), "FIX.4.4", 0);
        return session;
    };

    // logon is answered with our own logon carrying the same heartbeat interval
    {
        Session session("MIRAGE", "CLIENT");
        auto step = session.logon(from_client("A", 1, {{108, "30"}}), "FIX.4.4", 0);
        auto out = decoded(step.bytes);
        expect(msg_types(out), {"A"});
        expect(find(out[0], 49), std::optional<std::string_view>("MIRAGE"));
        expect(find(out[0], 56), std::optional<std::string_view>("CLIENT"));
        expect(find(out[0], 108), std::optional<std::string_view>("30"));
        expect(seq_of(out[0]), std::int64_t{1});
        expect(session.connected(), true);
        expect(session.next_incoming(), MsgSeqNum{2});
        expect(step.bytes.starts_with("8=FIX.4.4"), true);
    }

    // FIXT.1.1 sessions echo the application version, defaulting to FIX 5.0 SP2
    {
        Session session("MIRAGE", "CLIENT");
        auto step = session.logon(from_client("A", 1, {{108, "30"}, {1137, "9"}}), "FIXT.1.1", 0);
        auto out = decoded(step.bytes);
        expect(find(out[0], 1137), std::optional<std::string_view>("9"));
        expect(step.bytes.starts_with("8=FIXT.1.1"), true);
    }

    // a test request is answered with a heartbeat carrying its id
    {
        auto session = logged_on();
        auto out = decoded(session.receive(from_client("1", 2, {{112, "ping"}}), second).bytes);
        expect(msg_types(out), {"0"});
        expect(find(out[0], 112), std::optional<std::string_view>("ping"));
    }

    // timers: heartbeat when quiet, test request when the client is silent, then disconnect
    {
        auto session = logged_on();
        expect(session.on_timer(29 * second).bytes, std::string());
        expect(msg_types(decoded(session.on_timer(30 * second).bytes)), {"0"});
        expect(msg_types(decoded(session.on_timer(36 * second).bytes)), {"1"});
        expect(session.on_timer(50 * second).close, false);
        auto gone = session.on_timer(66 * second);
        expect(gone.close, true);
        expect(msg_types(decoded(gone.bytes)), {"5"});
        expect(session.connected(), false);
    }

    // a gap asks for a resend once; resent messages then arrive in order
    {
        auto session = logged_on();
        auto ask = decoded(session.receive(from_client("D", 5), second).bytes);
        expect(msg_types(ask), {"2"});
        expect(find(ask[0], 7), std::optional<std::string_view>("2"));
        expect(find(ask[0], 16), std::optional<std::string_view>("0"));
        expect(session.receive(from_client("D", 6), second).bytes, std::string());
        expect(
            session.receive(from_client("D", 2, {{43, "Y"}}), second).app.size(), std::size_t{1});
        auto filled =
            session.receive(from_client("4", 3, {{43, "Y"}, {123, "Y"}, {36, "5"}}), second);
        expect(filled.app.size(), std::size_t{0});
        expect(
            session.receive(from_client("D", 5, {{43, "Y"}}), second).app.size(), std::size_t{1});
        expect(
            session.receive(from_client("D", 6, {{43, "Y"}}), second).app.size(), std::size_t{1});
        expect(session.next_incoming(), MsgSeqNum{7});
        // the gap is closed, so a new gap asks again
        expect(msg_types(decoded(session.receive(from_client("D", 9), second).bytes)), {"2"});
    }

    // too low: logout unless it is a possible duplicate
    {
        auto session = logged_on();
        session.receive(from_client("0", 2), second);
        expect(session.receive(from_client("0", 2, {{43, "Y"}}), second).close, false);
        auto step = session.receive(from_client("0", 2), second);
        expect(step.close, true);
        auto out = decoded(step.bytes);
        expect(
            find(out[0], 58),
            std::optional<std::string_view>("MsgSeqNum too low, expecting 3 but received 2"));
    }

    // resend: application messages again with PossDupFlag, admin ones as one gap fill
    {
        auto session = logged_on();
        session.send(order_message("a"), second);
        session.send(order_message("b"), 2 * second);
        session.on_timer(40 * second);  // heartbeat, seq 4
        session.send(order_message("c"), 41 * second);
        auto out =
            decoded(session.receive(from_client("2", 2, {{7, "1"}, {16, "0"}}), 50 * second).bytes);
        expect(msg_types(out), {"4", "8", "8", "4", "8"});
        expect(seq_of(out[0]), std::int64_t{1});
        expect(find(out[0], 36), std::optional<std::string_view>("2"));
        expect(find(out[0], 123), std::optional<std::string_view>("Y"));
        expect(seq_of(out[1]), std::int64_t{2});
        expect(find(out[1], 43), std::optional<std::string_view>("Y"));
        expect(find(out[1], 122), std::optional<std::string_view>(format_time(second)));
        expect(find(out[1], 11), std::optional<std::string_view>("a"));
        expect(seq_of(out[3]), std::int64_t{4});
        expect(seq_of(out[4]), std::int64_t{5});
        // a bounded range resends only that part
        auto part =
            decoded(session.receive(from_client("2", 3, {{7, "3"}, {16, "3"}}), 51 * second).bytes);
        expect(msg_types(part), {"8"});
        expect(find(part[0], 11), std::optional<std::string_view>("b"));
    }

    // messages sent while disconnected are stored and recovered after reconnecting
    {
        auto session = logged_on();
        session.disconnected();
        expect(session.send(order_message("fill"), second).bytes, std::string());
        auto back =
            decoded(session.logon(from_client("A", 2, {{108, "30"}}), "FIX.4.4", 2 * second).bytes);
        expect(seq_of(back[0]), std::int64_t{3});
        auto out =
            decoded(session.receive(from_client("2", 3, {{7, "2"}, {16, "0"}}), 3 * second).bytes);
        expect(msg_types(out), {"8", "4"});
        expect(find(out[0], 11), std::optional<std::string_view>("fill"));
    }

    // a client logging on with a higher sequence number than expected is asked to resend
    {
        auto session = logged_on();
        session.disconnected();
        auto out =
            decoded(session.logon(from_client("A", 7, {{108, "30"}}), "FIX.4.4", second).bytes);
        expect(msg_types(out), {"A", "2"});
        expect(find(out[1], 7), std::optional<std::string_view>("2"));
    }

    // logon with a sequence number below what we expect is refused
    {
        auto session = logged_on();
        session.receive(from_client("0", 2), second);
        session.disconnected();
        auto step = session.logon(from_client("A", 1, {{108, "30"}}), "FIX.4.4", second);
        expect(step.close, true);
        expect(msg_types(decoded(step.bytes)), {"5"});
    }

    // ResetSeqNumFlag starts both sides from 1 again
    {
        auto session = logged_on();
        session.send(order_message("a"), second);
        session.disconnected();
        auto out = decoded(
            session.logon(from_client("A", 1, {{108, "30"}, {141, "Y"}}), "FIX.4.4", second).bytes);
        expect(seq_of(out[0]), std::int64_t{1});
        expect(find(out[0], 141), std::optional<std::string_view>("Y"));
        expect(session.next_incoming(), MsgSeqNum{2});
    }

    // sequence reset in reset mode moves the expected number regardless of MsgSeqNum
    {
        auto session = logged_on();
        session.receive(from_client("4", 99, {{36, "20"}}), second);
        expect(session.next_incoming(), MsgSeqNum{20});
    }

    // the client logs out: we answer and close
    {
        auto session = logged_on();
        auto step = session.receive(from_client("5", 2), second);
        expect(step.close, true);
        expect(msg_types(decoded(step.bytes)), {"5"});
        expect(session.connected(), false);
    }

    // fault: skipped sequence numbers show up as a gap that resend fills
    {
        auto session = logged_on();
        session.skip_outgoing(3);
        auto out = decoded(session.send(order_message("a"), second).bytes);
        expect(seq_of(out[0]), std::int64_t{5});
        auto resent =
            decoded(session.receive(from_client("2", 2, {{7, "2"}, {16, "0"}}), second).bytes);
        expect(msg_types(resent), {"4", "8"});
        expect(find(resent[0], 36), std::optional<std::string_view>("5"));
    }

    // fault: held messages get no sequence number until released, so resend cannot leak them
    {
        auto session = logged_on();
        session.hold(true);
        expect(session.send(order_message("a"), second).bytes, std::string());
        expect(session.send(order_message("b"), second).bytes, std::string());
        expect(msg_types(decoded(session.on_timer(31 * second).bytes)), {"0"});
        auto out = decoded(session.release(32 * second).bytes);
        expect(msg_types(out), {"8", "8"});
        expect(seq_of(out[0]), std::int64_t{3});
        expect(seq_of(out[1]), std::int64_t{4});
    }

    // fault: a refused logon gets a logout with the reason
    {
        Session session("MIRAGE", "CLIENT");
        auto step = session.refuse("FIX.4.4", "logon refused by test", 0);
        expect(step.close, true);
        auto out = decoded(step.bytes);
        expect(find(out[0], 58), std::optional<std::string_view>("logon refused by test"));
    }

    // application messages are handed up, admin messages are not
    {
        auto session = logged_on();
        auto step = session.receive(from_client("D", 2, {{11, "x"}}), second);
        expect(step.app.size(), std::size_t{1});
        expect(step.app[0].type, std::string("D"));
        expect(session.receive(from_client("0", 3), second).app.size(), std::size_t{0});
    }
}

// a FIX client on one connection, speaking raw bytes to a gateway
struct FixClient
{
    fix::Gateway* gateway = nullptr;
    fix::ConnectionId connection = 1;
    std::string comp_id = "CLIENT";
    std::string begin_string = "FIX.4.4";
    std::int64_t seq = 1;
    bool closed = false;

    auto send(std::string type, std::vector<fix::Field> fields, Ns now = 0) -> fix::Actions
    {
        fix::Message m{
            .type = std::move(type),
            .fields =
                {{49, comp_id},
                 {56, "MIRAGE"},
                 {34, std::to_string(seq++)},
                 {52, fix::format_time(now)}},
        };
        m.fields.insert(m.fields.end(), fields.begin(), fields.end());
        return gateway->on_bytes(connection, fix::encode(begin_string, m), now);
    }

    // what this client received from some gateway actions
    auto take(const fix::Actions& actions) -> std::vector<fix::Message>
    {
        std::string bytes;
        for (const auto& out : actions.sends)
        {
            if (out.connection == connection)
            {
                bytes += out.bytes;
            }
        }
        for (auto id : actions.closes)
        {
            closed = closed || id == connection;
        }
        return decoded(bytes);
    }

    auto ask(std::string type, std::vector<fix::Field> fields, Ns now = 0)
        -> std::vector<fix::Message>
    {
        return take(send(std::move(type), std::move(fields), now));
    }

    auto logon(Ns now = 0) -> std::vector<fix::Message>
    {
        return ask("A", {{98, "0"}, {108, "30"}}, now);
    }

    auto order(
        std::string id, std::string side, std::string price, std::string qty, std::string tif = "0")
        -> fix::Actions
    {
        return send(
            "D",
            {{11, id}, {55, "ACME"}, {54, side}, {38, qty}, {40, "2"}, {44, price}, {59, tif}});
    }
};

static auto tag(const fix::Message& m, int t) -> std::string
{
    return std::string(fix::find(m, t).value_or("<missing>"));
}

static void fix_gateway_tests()
{
    using namespace fix;
    std::vector<Instrument> instruments{{.id = 1, .symbol = "ACME", .price_decimals = 2}};
    auto exchange = [&]
    {
        return Exchange{.engine = Engine(instruments)};
    };

    // a limit order is acked with a full execution report
    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .comp_id = "ALICE"};
        expect(msg_types(alice.logon()), {"A"});
        auto out = alice.take(alice.order("a1", "1", "125.00", "10"));
        expect(msg_types(out), {"8"});
        expect(tag(out[0], 11), std::string("a1"));
        expect(tag(out[0], 150), std::string("0"));
        expect(tag(out[0], 39), std::string("0"));
        expect(tag(out[0], 55), std::string("ACME"));
        expect(tag(out[0], 54), std::string("1"));
        expect(tag(out[0], 38), std::string("10"));
        expect(tag(out[0], 44), std::string("125.00"));
        expect(tag(out[0], 151), std::string("10"));
        expect(tag(out[0], 14), std::string("0"));
        expect(tag(out[0], 20), std::string("<missing>"));
        expect(ex.engine.best(1, Side::BUY), std::optional<Price>(12500));
    }

    // two clients trade: each hears about its own side of the fill
    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .connection = 1, .comp_id = "ALICE"};
        FixClient bob{.gateway = &gateway, .connection = 2, .comp_id = "BOB"};
        alice.logon();
        bob.logon();
        alice.order("a1", "2", "125.05", "10");
        auto actions = bob.order("b1", "1", "125.10", "4");
        auto to_bob = bob.take(actions);
        auto to_alice = alice.take(actions);
        expect(msg_types(to_bob), {"8", "8"});
        expect(tag(to_bob[1], 150), std::string("F"));
        expect(tag(to_bob[1], 39), std::string("2"));
        expect(tag(to_bob[1], 31), std::string("125.05"));
        expect(tag(to_bob[1], 32), std::string("4"));
        expect(tag(to_bob[1], 6), std::string("125.050000"));
        expect(msg_types(to_alice), {"8"});
        expect(tag(to_alice[0], 11), std::string("a1"));
        expect(tag(to_alice[0], 39), std::string("1"));
        expect(tag(to_alice[0], 151), std::string("6"));
        expect(gateway.trader_of("ALICE") != gateway.trader_of("BOB"), true);
    }

    // FIX 4.2 clients get ExecTransType and partial/full fill ExecTypes
    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient old{
            .gateway = &gateway, .connection = 1, .comp_id = "OLD", .begin_string = "FIX.4.2"};
        FixClient bob{.gateway = &gateway, .connection = 2, .comp_id = "BOB"};
        old.logon();
        bob.logon();
        bob.order("b1", "2", "125.00", "3");
        auto out = old.take(old.order("o1", "1", "125.00", "5"));
        expect(msg_types(out), {"8", "8"});
        expect(tag(out[0], 20), std::string("0"));
        expect(tag(out[1], 150), std::string("1"));
        expect(tag(out[1], 39), std::string("1"));
        expect(out.size() > 0 && decoded(fix::encode("FIX.4.2", out[1])).size() == 1, true);
    }

    // FIXT.1.1 logon is answered in kind
    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient modern{.gateway = &gateway, .comp_id = "NEW", .begin_string = "FIXT.1.1"};
        auto out = modern.ask("A", {{98, "0"}, {108, "30"}, {1137, "9"}});
        expect(tag(out[0], 1137), std::string("9"));
        expect(msg_types(modern.take(modern.order("n1", "1", "1.00", "1"))), {"8"});
    }

    // cancel and replace: answers carry the new ClOrdID and point back with OrigClOrdID
    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .comp_id = "ALICE"};
        alice.logon();
        alice.order("a1", "1", "125.00", "10");
        auto replaced = alice.ask(
            "G", {{11, "a2"},
                  {41, "a1"},
                  {55, "ACME"},
                  {54, "1"},
                  {38, "6"},
                  {40, "2"},
                  {44, "125.00"}});
        expect(tag(replaced[0], 150), std::string("5"));
        expect(tag(replaced[0], 11), std::string("a2"));
        expect(tag(replaced[0], 41), std::string("a1"));
        expect(tag(replaced[0], 38), std::string("6"));
        // the old id is gone, the new one cancels
        auto stale = alice.ask("F", {{11, "a3"}, {41, "a1"}, {55, "ACME"}, {54, "1"}});
        expect(msg_types(stale), {"9"});
        expect(tag(stale[0], 102), std::string("1"));
        expect(tag(stale[0], 434), std::string("1"));
        expect(tag(stale[0], 41), std::string("a1"));
        auto cancelled = alice.ask("F", {{11, "a4"}, {41, "a2"}, {55, "ACME"}, {54, "1"}});
        expect(tag(cancelled[0], 150), std::string("4"));
        expect(tag(cancelled[0], 39), std::string("4"));
        expect(tag(cancelled[0], 11), std::string("a4"));
        expect(tag(cancelled[0], 41), std::string("a2"));
        expect(ex.engine.orders(1).empty(), true);
        // a replace of an unknown order says it was a replace
        auto unknown = alice.ask(
            "G",
            {{11, "a5"}, {41, "zz"}, {55, "ACME"}, {54, "1"}, {38, "1"}, {40, "2"}, {44, "1.00"}});
        expect(tag(unknown[0], 434), std::string("2"));
    }

    // rejects say why, with OrdRejReason where FIX has one
    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .comp_id = "ALICE"};
        alice.logon();
        auto unknown = alice.ask(
            "D", {{11, "x1"}, {55, "NOPE"}, {54, "1"}, {38, "1"}, {40, "2"}, {44, "1.00"}});
        expect(tag(unknown[0], 150), std::string("8"));
        expect(tag(unknown[0], 103), std::string("1"));
        expect(tag(unknown[0], 55), std::string("NOPE"));
        auto precise = alice.take(alice.order("x2", "1", "1.001", "1"));
        expect(tag(precise[0], 58), std::string("Price missing or with more than 2 decimals"));
        auto stop = alice.ask("D", {{11, "x3"}, {55, "ACME"}, {54, "1"}, {38, "1"}, {40, "3"}});
        expect(tag(stop[0], 150), std::string("8"));
        gateway.control(backdoor::SetStatus{.instrument = 1, .status = TradingStatus::HALTED}, 0);
        auto halted = alice.take(alice.order("x4", "1", "1.00", "1"));
        expect(tag(halted[0], 103), std::string("2"));
        expect(tag(halted[0], 58), std::string("market closed or halted"));
        auto odd = alice.ask("R", {{131, "q"}});
        expect(msg_types(odd), {"j"});
        expect(tag(odd[0], 372), std::string("R"));
    }

    // duplicate ClOrdID and post-only crossing are refused
    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .comp_id = "ALICE"};
        alice.logon();
        alice.order("a1", "2", "1.00", "1");
        expect(
            tag(alice.take(alice.order("a1", "2", "1.01", "1"))[0], 58),
            std::string("duplicate ClOrdID"));
        auto post = alice.ask(
            "D",
            {{11, "p1"}, {55, "ACME"}, {54, "1"}, {38, "1"}, {40, "2"}, {44, "1.00"}, {18, "6"}});
        expect(tag(post[0], 150), std::string("8"));
    }

    // unsolicited cancels keep the order's own ClOrdID; expiry at the close is ExecType C
    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .comp_id = "ALICE"};
        alice.logon();
        auto ioc = alice.take(alice.order("i1", "1", "1.00", "5", "3"));
        expect(msg_types(ioc), {"8", "8"});
        expect(tag(ioc[1], 150), std::string("4"));
        expect(tag(ioc[1], 11), std::string("i1"));
        expect(tag(ioc[1], 41), std::string("<missing>"));
        alice.order("d1", "1", "1.00", "5");
        auto close = alice.take(gateway.control(
            backdoor::SetStatus{.instrument = 1, .status = TradingStatus::CLOSED}, 1));
        expect(tag(close[0], 150), std::string("C"));
        expect(tag(close[0], 39), std::string("C"));
    }

    // orders injected through the backdoor trade with clients but tell nobody
    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .comp_id = "ALICE"};
        alice.logon();
        auto injected = gateway.control(
            backdoor::InjectOrder{
                .order =
                    {.trader = 9, .instrument = 1, .side = Side::SELL, .price = 100, .qty = 5}},
            0);
        expect(injected.sends.size(), std::size_t{0});
        auto fill = alice.take(alice.order("a1", "1", "1.00", "5"));
        expect(tag(fill[1], 39), std::string("2"));
    }

    // logons that are not for us, or not logons, are closed without an answer
    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient stranger{.gateway = &gateway, .connection = 1};
        fix::Message wrong{
            .type = "A", .fields = {{49, "X"}, {56, "SOMEONE"}, {34, "1"}, {108, "30"}}};
        auto actions = gateway.on_bytes(1, fix::encode("FIX.4.4", wrong), 0);
        expect(stranger.take(actions).size(), std::size_t{0});
        expect(stranger.closed, true);
        FixClient rude{.gateway = &gateway, .connection = 2, .comp_id = "RUDE"};
        rude.take(rude.order("r1", "1", "1.00", "1"));
        expect(rude.closed, true);
        FixClient alice{.gateway = &gateway, .connection = 3, .comp_id = "ALICE"};
        FixClient twin{.gateway = &gateway, .connection = 4, .comp_id = "ALICE"};
        alice.logon();
        twin.logon();
        expect(twin.closed, true);
        expect(alice.closed, false);
    }

    // fault: a dropped connection misses a fill, then recovers it with a resend request
    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .connection = 1, .comp_id = "ALICE"};
        FixClient bob{.gateway = &gateway, .connection = 2, .comp_id = "BOB"};
        alice.logon();
        bob.logon();
        alice.order("a1", "2", "1.00", "5");
        alice.take(gateway.apply(fault::Disconnect{.comp_id = "ALICE"}, 1));
        expect(alice.closed, true);
        auto missed = bob.order("b1", "1", "1.00", "5");
        expect(alice.take(missed).size(), std::size_t{0});
        FixClient again{.gateway = &gateway, .connection = 3, .comp_id = "ALICE", .seq = alice.seq};
        auto back = again.logon(2);
        expect(seq_of(back[0]), std::int64_t{4});
        auto recovered = again.ask("2", {{7, "3"}, {16, "0"}}, 3);
        expect(msg_types(recovered), {"8", "4"});
        expect(tag(recovered[0], 43), std::string("Y"));
        expect(tag(recovered[0], 39), std::string("2"));
    }

    // faults: refused logon, held acks, skipped sequence numbers
    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        gateway.apply(fault::RefuseLogons{.comp_id = "ALICE"}, 0);
        FixClient refused{.gateway = &gateway, .connection = 1, .comp_id = "ALICE"};
        auto out = refused.logon();
        expect(msg_types(out), {"5"});
        expect(tag(out[0], 58), std::string("logon refused"));
        expect(refused.closed, true);

        FixClient alice{.gateway = &gateway, .connection = 2, .comp_id = "ALICE", .seq = 1};
        expect(msg_types(alice.logon()), {"A"});
        alice.take(gateway.apply(fault::HoldAcks{.comp_id = "ALICE"}, 0));
        expect(alice.take(alice.order("a1", "1", "1.00", "1")).size(), std::size_t{0});
        auto released = alice.take(gateway.apply(fault::ReleaseAcks{.comp_id = "ALICE"}, 1));
        expect(msg_types(released), {"8"});
        expect(tag(released[0], 11), std::string("a1"));

        gateway.apply(fault::SkipSeq{.comp_id = "ALICE", .count = 5}, 1);
        auto before = seq_of(released[0]);
        auto skipped = alice.take(alice.order("a2", "1", "1.00", "1"));
        expect(seq_of(skipped[0]), before + 6);
    }

    // the timer runs the exchange schedule and tells clients what it did
    {
        std::vector<Instrument> scheduled{{
            .id = 1,
            .symbol = "ACME",
            .price_decimals = 2,
            .schedule = {{.at = 100, .status = TradingStatus::CLOSED}},
        }};
        auto ex = Exchange{.engine = Engine(scheduled)};
        Gateway gateway(ex, scheduled, {});
        FixClient alice{.gateway = &gateway, .comp_id = "ALICE"};
        alice.logon();
        alice.order("a1", "1", "1.00", "1");
        auto out = alice.take(gateway.on_timer(100));
        expect(msg_types(out), {"8"});
        expect(tag(out[0], 150), std::string("C"));
    }
}

int main()
{
    engine_tests();
    rules_tests();
    feed_tests();
    exchange_tests();
    venue_tests();
    fix_message_tests();
    fix_session_tests();
    fix_gateway_tests();
    std::println("all tests passed");
}
