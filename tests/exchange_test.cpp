#include "mirage/exchange.hpp"

#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

namespace
{

auto seqs(const std::vector<Packet>& packets) -> std::vector<SeqNum>
{
    std::vector<SeqNum> result;
    for (const auto& p : packets)
    {
        result.push_back(p.seq);
    }
    return result;
}

}  // namespace

int main()
{
    auto make = []
    {
        return Exchange{
            .engine = Engine({{.id = ES, .symbol = "ESZ6", .tick_table = {{.tick = 25}}}})};
    };

    {
        auto exchange = make();
        submit(exchange, limit(ALICE, Side::SELL, 5000, 1), 0);
        auto d = submit(exchange, limit(BOB, Side::BUY, 5000, 1), 1);
        expect(d.execs.size(), std::size_t{3});
        expect(seqs(d.packets), {2});
        expect(d.packets[0].updates[0].type, MdType::TRADE);
    }

    {
        auto exchange = make();
        control(exchange, backdoor::DropPackets{.count = 1}, 0);
        expect(seqs(submit(exchange, limit(ALICE, Side::BUY, 5000, 1), 0).packets), {});
        auto snap = snapshot(exchange, ES);
        expect(snap.seq, SeqNum{1});
        expect(snap.orders.size(), std::size_t{1});
        expect(snap.orders[0].price, Price{5000});
    }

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

    {
        auto exchange = make();
        control(exchange, backdoor::PauseFeed{}, 0);
        expect(seqs(submit(exchange, limit(ALICE, Side::BUY, 5000, 1), 0).packets), {});
        expect(seqs(submit(exchange, limit(ALICE, Side::BUY, 4975, 1), 0).packets), {});
        expect(seqs(control(exchange, backdoor::ResumeFeed{}, 1).packets), {1, 2});
    }
    std::println("exchange tests passed");
}
