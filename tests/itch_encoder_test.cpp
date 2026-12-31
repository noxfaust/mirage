#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "mirage/itch/encoder.hpp"
#include "mirage/itch/message.hpp"
#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

static_assert(size_of<itch::CrossTrade> == 40);

namespace
{

auto acme() -> Instrument
{
    return {
        .id = 7,
        .symbol = "ACME",
        .price_decimals = 2,
        .lot_size = 10,
        .initial_status = TradingStatus::CLOSED,
    };
}

auto decoded(const std::vector<std::string>& messages) -> std::vector<itch::Message>
{
    std::vector<itch::Message> result;
    for (const auto& bytes : messages)
    {
        auto message = itch::decode(bytes);
        expect(message.has_value(), true);
        result.push_back(*message);
    }
    return result;
}

auto packet(std::vector<MdUpdate> updates) -> Packet
{
    return {.seq = 1, .time = 1500, .updates = std::move(updates)};
}

auto add(OrderId id, Price price, Qty qty, InstrumentId instrument = 7) -> MdUpdate
{
    return {
        .type = MdType::ADD,
        .instrument = instrument,
        .order_id = id,
        .side = Side::BUY,
        .price = price,
        .qty = qty,
        .time = 1500,
    };
}

auto update(MdType type, OrderId id, Qty qty = 0, Price price = 0, TradeId trade = 0) -> MdUpdate
{
    return {
        .type = type,
        .instrument = 7,
        .order_id = id,
        .side = Side::SELL,
        .price = price,
        .qty = qty,
        .trade_id = trade,
        .time = 1500,
    };
}

auto status(TradingStatus to) -> MdUpdate
{
    return {.type = MdType::STATUS, .instrument = 7, .status = to, .time = 1500};
}

auto check_error(Instrument instrument) -> std::string
{
    return itch::check({instrument}).value_or("ok");
}

}  // namespace

int main()
{
    // opening messages: system event, then each instrument's directory entry and status
    {
        itch::Encoder encoder({acme()}, 1000);
        auto start = decoded(encoder.start());
        expect(start.size(), std::size_t{3});
        expect(std::get<itch::SystemEvent>(start[0]).event_code, 'O');
        auto& directory = std::get<itch::StockDirectory>(start[1]);
        expect(trimmed(directory.stock), std::string_view("ACME"));
        expect(directory.round_lot_size, std::uint32_t{10});
        expect(directory.header.stock_locate, std::uint16_t{7});
        expect(std::get<itch::StockTradingAction>(start[2]).trading_state, 'H');
    }

    // book changes
    {
        itch::Encoder encoder({acme()}, 1000);
        auto added = decoded(encoder.encode(packet({add(5, 12505, 30)})));
        expect(added.size(), std::size_t{1});
        auto& a = std::get<itch::AddOrder>(added[0]);
        expect(a.header.stock_locate, std::uint16_t{7});
        expect(a.header.tracking_number, std::uint16_t{0});
        expect(a.header.timestamp.value, std::uint64_t{500});
        expect(a.order_reference_number, std::uint64_t{5});
        expect(a.side, 'B');
        expect(a.shares, std::uint32_t{30});
        expect(trimmed(a.stock), std::string_view("ACME"));
        expect(a.price, std::uint32_t{1'250'500});

        // the execution already shrinks the order, so the MODIFY after it is not sent
        auto partial = decoded(encoder.encode(packet({
            update(MdType::TRADE, 5, 10, 12505, 9),
            update(MdType::MODIFY, 5, 20, 12505),
        })));
        expect(partial.size(), std::size_t{1});
        auto& e = std::get<itch::OrderExecuted>(partial[0]);
        expect(e.order_reference_number, std::uint64_t{5});
        expect(e.executed_shares, std::uint32_t{10});
        expect(e.match_number, std::uint64_t{9});

        auto cancelled = decoded(encoder.encode(packet({update(MdType::MODIFY, 5, 15, 12505)})));
        expect(cancelled.size(), std::size_t{1});
        expect(std::get<itch::OrderCancel>(cancelled[0]).cancelled_shares, std::uint32_t{5});

        auto filled = decoded(encoder.encode(packet({
            update(MdType::TRADE, 5, 15, 12505, 10),
            update(MdType::DELETE, 5, 0, 12505),
        })));
        expect(filled.size(), std::size_t{1});
        expect(std::get<itch::OrderExecuted>(filled[0]).executed_shares, std::uint32_t{15});

        encoder.encode(packet({add(6, 12000, 50)}));
        auto deleted = decoded(encoder.encode(packet({update(MdType::DELETE, 6, 0, 12000)})));
        expect(deleted.size(), std::size_t{1});
        expect(std::get<itch::OrderDelete>(deleted[0]).order_reference_number, std::uint64_t{6});
    }

    // a trade away from the resting order's price says so
    {
        itch::Encoder encoder({acme()}, 1000);
        encoder.encode(packet({add(5, 12505, 30)}));
        auto out = decoded(encoder.encode(packet({update(MdType::TRADE, 5, 10, 12500, 3)})));
        auto& c = std::get<itch::OrderExecutedWithPrice>(out[0]);
        expect(c.execution_price, std::uint32_t{1'250'000});
        expect(c.printable, 'Y');
    }

    // an auction trade names no order
    {
        itch::Encoder encoder({acme()}, 1000);
        auto out = decoded(encoder.encode(packet({update(MdType::TRADE, 0, 40, 12000, 11)})));
        expect(out.size(), std::size_t{1});
        auto& q = std::get<itch::CrossTrade>(out[0]);
        expect(q.shares, std::uint64_t{40});
        expect(trimmed(q.stock), std::string_view("ACME"));
        expect(q.cross_price, std::uint32_t{1'200'000});
        expect(q.match_number, std::uint64_t{11});
    }

    // trading status
    {
        itch::Encoder encoder({acme()}, 1000);
        auto state = [&](TradingStatus to)
        {
            return std::get<itch::StockTradingAction>(
                       decoded(encoder.encode(packet({status(to)})))[0])
                .trading_state;
        };
        expect(state(TradingStatus::CONTINUOUS), 'T');
        expect(state(TradingStatus::AUCTION), 'Q');
        expect(state(TradingStatus::HALTED), 'H');
        expect(state(TradingStatus::CLOSED), 'H');
    }

    // prices scale from the instrument's decimals to ITCH's 4
    {
        auto whole = acme();
        whole.price_decimals = 0;
        auto fine = acme();
        fine.id = 8;
        fine.price_decimals = 4;
        itch::Encoder encoder({whole, fine}, 1000);
        auto out = decoded(encoder.encode(packet({add(1, 125, 1), add(2, 12505, 1, 8)})));
        expect(std::get<itch::AddOrder>(out[0]).price, std::uint32_t{1'250'000});
        expect(std::get<itch::AddOrder>(out[1]).price, std::uint32_t{12'505});
    }

    // prices ITCH can carry: positive and within 32 bits at 4 decimals
    {
        std::vector<Instrument> instruments{acme()};
        itch::fit_prices(instruments);
        expect(instruments[0].min_price, Price{1});
        expect(instruments[0].max_price, Price{42'949'672});
        instruments[0].max_price = 1000;
        itch::fit_prices(instruments);
        expect(instruments[0].max_price, Price{1000});
    }

    // instruments ITCH can't carry
    {
        auto edge = acme();
        edge.id = 65535;
        edge.symbol = "ABCDEFGH";
        edge.price_decimals = 4;
        expect(check_error(edge), std::string("ok"));
        auto big_id = acme();
        big_id.id = 65536;
        expect(check_error(big_id), std::string("instrument 65536: id must be at most 65535"));
        auto long_symbol = acme();
        long_symbol.symbol = "ABCDEFGHI";
        expect(
            check_error(long_symbol),
            std::string("instrument 7: symbol \"ABCDEFGHI\" is longer than 8 characters"));
        auto too_fine = acme();
        too_fine.price_decimals = 5;
        expect(
            check_error(too_fine), std::string("instrument 7: ITCH prices have 4 decimals, not 5"));
        auto huge = acme();
        huge.max_qty = Qty{1} << 32;
        expect(check_error(huge), std::string("instrument 7: max_qty must fit 32 bits"));
    }

    std::println("itch encoder tests passed");
}
