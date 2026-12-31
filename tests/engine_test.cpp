#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

int main()
{
    using enum ExecType;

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

    {
        auto engine = es_engine();
        engine.handle(limit(ALICE, Side::SELL, 5000, 3), 0);
        auto out = engine.handle(limit(BOB, Side::BUY, 5000, 10, TimeInForce::IOC), 1);
        expect(types(out), {NEW, TRADE, TRADE, CANCELED});
        expect(out.execs.back().cancel_reason, CancelReason::UNFILLED);
        expect(engine.orders(ES).empty(), true);
    }

    {
        auto engine = es_engine();
        engine.handle(limit(ALICE, Side::SELL, 5000, 3), 0);
        auto out = engine.handle(limit(BOB, Side::BUY, 5000, 10, TimeInForce::FOK), 1);
        expect(types(out), {NEW, CANCELED});
        expect(engine.orders(ES).size(), std::size_t{1});
        auto full = engine.handle(limit(BOB, Side::BUY, 5000, 3, TimeInForce::FOK), 2);
        expect(types(full), {NEW, TRADE, TRADE});
    }

    {
        auto engine = es_engine();
        auto out = engine.handle(
            NewOrder{.trader = ALICE, .instrument = ES, .type = OrderType::MARKET, .qty = 1}, 0);
        expect(types(out), {NEW, CANCELED});
        expect(engine.orders(ES).empty(), true);
    }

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

    // prices outside the instrument's range are refused, e.g. what its feed can't carry
    {
        auto engine = es_engine({.min_price = 25, .max_price = 10'000});
        auto reason = [&](Request r)
        {
            return engine.handle(r, 0).execs[0].reject_reason;
        };
        expect(reason(limit(ALICE, Side::BUY, 10'025, 1)), RejectReason::PRICE_OUT_OF_BAND);
        expect(reason(limit(ALICE, Side::BUY, 0, 1)), RejectReason::PRICE_OUT_OF_BAND);
        expect(reason(limit(ALICE, Side::BUY, -25, 1)), RejectReason::PRICE_OUT_OF_BAND);
        expect(reason(limit(ALICE, Side::BUY, 10'000, 1)), RejectReason::NONE);
        expect(reason(limit(ALICE, Side::SELL, 25, 1)), RejectReason::NONE);
    }

    // cancels still work while halted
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

    {
        auto engine = es_engine({.stp = SelfTradePrevention::CANCEL_AGGRESSOR});
        engine.handle(limit(ALICE, Side::SELL, 5000, 5), 0);
        auto out = engine.handle(limit(ALICE, Side::BUY, 5000, 5), 1);
        expect(types(out), {NEW, CANCELED});
        expect(engine.orders(ES).size(), std::size_t{1});
    }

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
    std::println("engine tests passed");
}
