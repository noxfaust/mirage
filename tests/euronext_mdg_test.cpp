#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <euronext_mdg/euronext_mdg.hpp>
#include <print>

#include "support.hpp"

using namespace mirage::test;
namespace mdg = euronext_mdg;

int main()
{
    // the generated codec lays out an order book update exactly as the Optiq schema says
    {
        std::array<std::byte, 256> buffer{};
        auto update = sbepp::make_view<mdg::messages::OrderUpdate>(buffer.data(), buffer.size());
        sbepp::fill_message_header(update);
        update.mDSeqNum(7);
        update.eventTime(1'000);
        auto orders = update.Orders();
        sbepp::fill_group_header(orders, 2);
        orders[0].symbolIndex(42);
        orders[0].actionType(mdg::types::MarketDataActionType_enum::NewOrder);
        orders[0].orderPriority(100);
        orders[0].orderPx(12'505);
        orders[0].orderSide(mdg::types::OrderSide_enum::Buy);
        orders[0].orderQuantity(10);
        orders[1].symbolIndex(42);
        orders[1].actionType(mdg::types::MarketDataActionType_enum::DeletionOfIdentifiedOrder);
        orders[1].orderPriority(99);
        // sbepp leaves unset optional fields as whatever the buffer held, so nulls are written
        orders[1].orderPx(sbepp::nullopt);

        // 8 byte SBE header, 18 byte root block, 2 byte group header, 40 bytes per order
        expect(sbepp::size_bytes(update), std::size_t{8 + 18 + 2 + 2 * 40});
        auto header = sbepp::get_header(update);
        expect(static_cast<int>(*header.templateId()), 1002);
        expect(static_cast<int>(*header.blockLength()), 18);
        // Optiq's group header is two single bytes, not SBE's usual two uint16s
        expect(static_cast<int>(buffer[26]), 40);
        expect(static_cast<int>(buffer[27]), 2);
        // little-endian: the sequence number's low byte comes first
        expect(static_cast<int>(buffer[8]), 7);

        auto read =
            sbepp::make_const_view<mdg::messages::OrderUpdate>(buffer.data(), buffer.size());
        expect(static_cast<std::uint64_t>(*read.mDSeqNum()), std::uint64_t{7});
        expect(static_cast<std::size_t>(read.Orders().size()), std::size_t{2});
        expect(*read.Orders()[0].orderPx(), std::int64_t{12'505});
        expect(
            read.Orders()[1].actionType(),
            mdg::types::MarketDataActionType_enum::DeletionOfIdentifiedOrder);
        expect(read.Orders()[1].orderPx().has_value(), false);
    }
    std::println("euronext mdg tests passed");
}
