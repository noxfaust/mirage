#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <tuple>
#include <variant>

#include "mirage/fixed_layout.hpp"

// NASDAQ TotalView-ITCH 5.0 messages; prices are uint32 with 4 implied decimals
namespace mirage::itch
{

// starts every message, after the type byte
struct Header
{
    std::uint16_t stock_locate = 0;
    std::uint16_t tracking_number = 0;
    UInt48 timestamp{};

    constexpr auto fields(this auto& self)
    {
        return std::tie(self.stock_locate, self.tracking_number, self.timestamp);
    }
};

struct SystemEvent
{
    static constexpr char TYPE = 'S';
    Header header{};
    // O start of messages, S start of system hours, Q start of market hours, M end of market
    // hours, E end of system hours, C end of messages
    char event_code = 'O';

    constexpr auto fields(this auto& self)
    {
        return std::tie(self.header, self.event_code);
    }
};

struct StockDirectory
{
    static constexpr char TYPE = 'R';
    Header header{};
    Alpha<8> stock{};
    char market_category = ' ';
    char financial_status_indicator = ' ';
    std::uint32_t round_lot_size = 0;
    char round_lots_only = 'N';
    char issue_classification = ' ';
    Alpha<2> issue_sub_type{};
    char authenticity = 'P';
    char short_sale_threshold_indicator = ' ';
    char ipo_flag = ' ';
    char luld_reference_price_tier = ' ';
    char etp_flag = ' ';
    std::uint32_t etp_leverage_factor = 0;
    char inverse_indicator = 'N';

    constexpr auto fields(this auto& self)
    {
        return std::tie(
            self.header, self.stock, self.market_category, self.financial_status_indicator,
            self.round_lot_size, self.round_lots_only, self.issue_classification,
            self.issue_sub_type, self.authenticity, self.short_sale_threshold_indicator,
            self.ipo_flag, self.luld_reference_price_tier, self.etp_flag, self.etp_leverage_factor,
            self.inverse_indicator);
    }
};

struct StockTradingAction
{
    static constexpr char TYPE = 'H';
    Header header{};
    Alpha<8> stock{};
    // H halted, P paused, Q quotation only, T trading
    char trading_state = 'T';
    char reserved = ' ';
    Alpha<4> reason{};

    constexpr auto fields(this auto& self)
    {
        return std::tie(self.header, self.stock, self.trading_state, self.reserved, self.reason);
    }
};

struct AddOrder
{
    static constexpr char TYPE = 'A';
    Header header{};
    std::uint64_t order_reference_number = 0;
    char side = 'B';
    std::uint32_t shares = 0;
    Alpha<8> stock{};
    std::uint32_t price = 0;

    constexpr auto fields(this auto& self)
    {
        return std::tie(
            self.header, self.order_reference_number, self.side, self.shares, self.stock,
            self.price);
    }
};

// executed at the resting order's price
struct OrderExecuted
{
    static constexpr char TYPE = 'E';
    Header header{};
    std::uint64_t order_reference_number = 0;
    std::uint32_t executed_shares = 0;
    std::uint64_t match_number = 0;

    constexpr auto fields(this auto& self)
    {
        return std::tie(
            self.header, self.order_reference_number, self.executed_shares, self.match_number);
    }
};

// executed at another price, e.g. an auction's
struct OrderExecutedWithPrice
{
    static constexpr char TYPE = 'C';
    Header header{};
    std::uint64_t order_reference_number = 0;
    std::uint32_t executed_shares = 0;
    std::uint64_t match_number = 0;
    char printable = 'Y';
    std::uint32_t execution_price = 0;

    constexpr auto fields(this auto& self)
    {
        return std::tie(
            self.header, self.order_reference_number, self.executed_shares, self.match_number,
            self.printable, self.execution_price);
    }
};

// a partial cancel; the order stays on the book
struct OrderCancel
{
    static constexpr char TYPE = 'X';
    Header header{};
    std::uint64_t order_reference_number = 0;
    std::uint32_t cancelled_shares = 0;

    constexpr auto fields(this auto& self)
    {
        return std::tie(self.header, self.order_reference_number, self.cancelled_shares);
    }
};

struct OrderDelete
{
    static constexpr char TYPE = 'D';
    Header header{};
    std::uint64_t order_reference_number = 0;

    constexpr auto fields(this auto& self)
    {
        return std::tie(self.header, self.order_reference_number);
    }
};

// the original order leaves the book and the new one joins at the back of its price level
struct OrderReplace
{
    static constexpr char TYPE = 'U';
    Header header{};
    std::uint64_t original_order_reference_number = 0;
    std::uint64_t new_order_reference_number = 0;
    std::uint32_t shares = 0;
    std::uint32_t price = 0;

    constexpr auto fields(this auto& self)
    {
        return std::tie(
            self.header, self.original_order_reference_number, self.new_order_reference_number,
            self.shares, self.price);
    }
};

struct CrossTrade
{
    static constexpr char TYPE = 'Q';
    Header header{};
    std::uint64_t shares = 0;
    Alpha<8> stock{};
    std::uint32_t cross_price = 0;
    std::uint64_t match_number = 0;
    // O opening, C closing, H halt or IPO, I intraday
    char cross_type = 'I';

    constexpr auto fields(this auto& self)
    {
        return std::tie(
            self.header, self.shares, self.stock, self.cross_price, self.match_number,
            self.cross_type);
    }
};

// shortcut: only the messages a lit order book needs; add MPID, imbalance, LULD and circuit
// breaker messages when a feed sends them
using Message = std::variant<
    SystemEvent, StockDirectory, StockTradingAction, AddOrder, OrderExecuted,
    OrderExecutedWithPrice, OrderCancel, OrderDelete, OrderReplace, CrossTrade>;

// one message body, without the MoldUDP64 length prefix
inline auto decode(std::string_view bytes) -> std::optional<Message>
{
    return decode_one_of<Message>(bytes);
}

}  // namespace mirage::itch
