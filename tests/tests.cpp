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
#include "mirage/fix/message.hpp"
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
        expect(venue->instruments.size(), std::size_t{2});
        const auto& acme = venue->instruments[0];
        const auto& globex = venue->instruments[1];
        expect(acme.symbol, std::string("ACME"));
        expect(acme.tick_table.size(), std::size_t{3});
        expect(acme.tick_table[1].tick, Price{5});
        expect(acme.lot_size, Qty{1});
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

int main()
{
    engine_tests();
    rules_tests();
    feed_tests();
    exchange_tests();
    venue_tests();
    fix_message_tests();
    std::println("all tests passed");
}
