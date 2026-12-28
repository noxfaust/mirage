#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

namespace
{

auto statuses(const Output& out) -> std::vector<TradingStatus>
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

auto trade_prices(const Output& out) -> std::vector<Price>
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

}  // namespace

int main()
{
    using enum ExecType;
    constexpr TraderId CAROL = 3;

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
    std::println("rules tests passed");
}
