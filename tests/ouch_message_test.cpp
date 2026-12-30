#include <cstdint>
#include <string>
#include <variant>

#include "mirage/ouch/message.hpp"
#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

// message lengths from the OUCH 4.2 spec
static_assert(size_of<ouch::EnterOrder> == 49);
static_assert(size_of<ouch::ReplaceOrder> == 47);
static_assert(size_of<ouch::CancelOrder> == 19);
static_assert(size_of<ouch::SystemEvent> == 10);
static_assert(size_of<ouch::Accepted> == 66);
static_assert(size_of<ouch::Replaced> == 80);
static_assert(size_of<ouch::Canceled> == 28);
static_assert(size_of<ouch::Executed> == 40);
static_assert(size_of<ouch::Rejected> == 24);

int main()
{
    // an enter order is laid out big-endian at the spec's offsets
    {
        ouch::EnterOrder order{
            .order_token = alpha<14>("ORD1"),
            .side = 'B',
            .shares = 0x01020304,
            .stock = alpha<8>("AAPL"),
            .price = 1'500'000,
            .time_in_force = ouch::IMMEDIATE_OR_CANCEL,
            .firm = alpha<4>("MIRA"),
        };
        auto bytes = encode(order);
        expect(bytes.size(), std::size_t{49});
        expect(bytes.substr(0, 15), std::string("OORD1          "));
        expect(bytes[15], 'B');
        expect(bytes.substr(16, 4), std::string("\x01\x02\x03\x04"));
        expect(bytes.substr(20, 8), std::string("AAPL    "));
        expect(bytes.substr(32, 4), std::string(4, '\0'));
        expect(bytes.substr(36, 4), std::string("MIRA"));

        auto decoded = ouch::decode_inbound(bytes);
        expect(decoded.has_value(), true);
        auto& got = std::get<ouch::EnterOrder>(*decoded);
        expect(trimmed(got.order_token), std::string_view("ORD1"));
        expect(got.shares, std::uint32_t{0x01020304});
        expect(got.price, std::uint32_t{1'500'000});
        expect(encode(got), bytes);
    }

    // the same type byte means different messages in each direction
    {
        auto replace = encode(ouch::ReplaceOrder{.replacement_order_token = alpha<14>("ORD2")});
        expect(std::holds_alternative<ouch::ReplaceOrder>(*ouch::decode_inbound(replace)), true);
        expect(ouch::decode_outbound(replace).has_value(), false);

        auto replaced = encode(
            ouch::Replaced{
                .timestamp = 34'200'000'000'000,
                .replacement_order_token = alpha<14>("ORD2"),
                .previous_order_token = alpha<14>("ORD1"),
            });
        auto got = std::get<ouch::Replaced>(*ouch::decode_outbound(replaced));
        expect(got.timestamp, std::uint64_t{34'200'000'000'000});
        expect(trimmed(got.previous_order_token), std::string_view("ORD1"));
        expect(trimmed(got.replacement_order_token), std::string_view("ORD2"));
    }

    // an execution report round-trips
    {
        auto bytes = encode(
            ouch::Executed{
                .order_token = alpha<14>("ORD1"),
                .executed_shares = 40,
                .execution_price = 1'499'900,
                .liquidity_flag = 'R',
                .match_number = 77,
            });
        auto got = std::get<ouch::Executed>(*ouch::decode_outbound(bytes));
        expect(got.executed_shares, std::uint32_t{40});
        expect(got.execution_price, std::uint32_t{1'499'900});
        expect(got.liquidity_flag, 'R');
        expect(got.match_number, std::uint64_t{77});
    }

    // a short message is rejected, not read past the end
    {
        auto bytes = encode(ouch::CancelOrder{.order_token = alpha<14>("ORD1")});
        expect(ouch::decode_inbound(bytes.substr(0, 18)).has_value(), false);
    }

    std::println("ouch message tests passed");
}
