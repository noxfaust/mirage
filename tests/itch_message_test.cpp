#include <cstdint>
#include <string>
#include <variant>

#include "mirage/itch/message.hpp"
#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

// message lengths from the ITCH 5.0 spec
static_assert(size_of<itch::SystemEvent> == 12);
static_assert(size_of<itch::StockDirectory> == 39);
static_assert(size_of<itch::StockTradingAction> == 25);
static_assert(size_of<itch::AddOrder> == 36);
static_assert(size_of<itch::OrderExecuted> == 31);
static_assert(size_of<itch::OrderExecutedWithPrice> == 36);
static_assert(size_of<itch::OrderCancel> == 23);
static_assert(size_of<itch::OrderDelete> == 19);
static_assert(size_of<itch::OrderReplace> == 35);

int main()
{
    // an add order is laid out big-endian at the spec's offsets
    {
        itch::AddOrder add{
            .header = {.stock_locate = 0x0102, .tracking_number = 3, .timestamp = {0x0A0B0C0D0E0F}},
            .order_reference_number = 0x1122334455667788,
            .side = 'S',
            .shares = 100,
            .stock = alpha<8>("AAPL"),
            .price = 1'234'500,
        };
        auto bytes = encode(add);
        expect(bytes.size(), std::size_t{36});
        expect(bytes.substr(0, 3), std::string("A\x01\x02"));
        expect(bytes.substr(5, 6), std::string("\x0A\x0B\x0C\x0D\x0E\x0F"));
        expect(bytes.substr(11, 8), std::string("\x11\x22\x33\x44\x55\x66\x77\x88"));
        expect(bytes[19], 'S');
        expect(bytes.substr(24, 8), std::string("AAPL    "));

        auto decoded = itch::decode(bytes);
        expect(decoded.has_value(), true);
        auto& got = std::get<itch::AddOrder>(*decoded);
        expect(got.header.timestamp.value, std::uint64_t{0x0A0B0C0D0E0F});
        expect(got.order_reference_number, std::uint64_t{0x1122334455667788});
        expect(got.price, std::uint32_t{1'234'500});
        expect(trimmed(got.stock), std::string_view("AAPL"));
        expect(encode(got), bytes);
    }

    // the type byte picks the message
    {
        auto bytes = encode(itch::OrderDelete{.order_reference_number = 9});
        expect(
            std::get<itch::OrderDelete>(*itch::decode(bytes)).order_reference_number,
            std::uint64_t{9});
        auto halt =
            encode(itch::StockTradingAction{.stock = alpha<8>("MSFT"), .trading_state = 'H'});
        expect(std::get<itch::StockTradingAction>(*itch::decode(halt)).trading_state, 'H');
    }

    // unknown types and wrong lengths are rejected, not read past the end
    {
        auto bytes = encode(itch::OrderDelete{});
        expect(itch::decode(bytes.substr(0, 18)).has_value(), false);
        expect(itch::decode(bytes + "x").has_value(), false);
        expect(itch::decode("").has_value(), false);
        bytes[0] = 'Z';
        expect(itch::decode(bytes).has_value(), false);
    }

    std::println("itch message tests passed");
}
