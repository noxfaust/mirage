#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <tuple>
#include <variant>

#include "mirage/fixed_layout.hpp"

// NASDAQ OUCH 4.2 messages; prices are uint32 with 4 implied decimals, timestamps are nanoseconds
// since midnight
namespace mirage::ouch
{

using Token = Alpha<14>;

// time in force is seconds; these two are the special values
inline constexpr std::uint32_t IMMEDIATE_OR_CANCEL = 0;
inline constexpr std::uint32_t MARKET_HOURS = 99'998;

// client to exchange

struct EnterOrder
{
    static constexpr char TYPE = 'O';
    Token order_token{};
    // B buy, S sell, T sell short, E sell short exempt
    char side = 'B';
    std::uint32_t shares = 0;
    Alpha<8> stock{};
    std::uint32_t price = 0;
    std::uint32_t time_in_force = MARKET_HOURS;
    Alpha<4> firm{};
    char display = 'Y';
    char capacity = 'A';
    char intermarket_sweep_eligibility = 'N';
    std::uint32_t minimum_quantity = 0;
    char cross_type = 'N';
    char customer_type = ' ';

    constexpr auto fields(this auto& self)
    {
        return std::tie(
            self.order_token, self.side, self.shares, self.stock, self.price, self.time_in_force,
            self.firm, self.display, self.capacity, self.intermarket_sweep_eligibility,
            self.minimum_quantity, self.cross_type, self.customer_type);
    }
};

struct ReplaceOrder
{
    static constexpr char TYPE = 'U';
    Token existing_order_token{};
    Token replacement_order_token{};
    std::uint32_t shares = 0;
    std::uint32_t price = 0;
    std::uint32_t time_in_force = MARKET_HOURS;
    char display = 'Y';
    char intermarket_sweep_eligibility = 'N';
    std::uint32_t minimum_quantity = 0;

    constexpr auto fields(this auto& self)
    {
        return std::tie(
            self.existing_order_token, self.replacement_order_token, self.shares, self.price,
            self.time_in_force, self.display, self.intermarket_sweep_eligibility,
            self.minimum_quantity);
    }
};

// `shares` is what should be left open; 0 cancels the whole order
struct CancelOrder
{
    static constexpr char TYPE = 'X';
    Token order_token{};
    std::uint32_t shares = 0;

    constexpr auto fields(this auto& self)
    {
        return std::tie(self.order_token, self.shares);
    }
};

// exchange to client

struct SystemEvent
{
    static constexpr char TYPE = 'S';
    std::uint64_t timestamp = 0;
    // S start of day, E end of day
    char event_code = 'S';

    constexpr auto fields(this auto& self)
    {
        return std::tie(self.timestamp, self.event_code);
    }
};

struct Accepted
{
    static constexpr char TYPE = 'A';
    std::uint64_t timestamp = 0;
    Token order_token{};
    char side = 'B';
    std::uint32_t shares = 0;
    Alpha<8> stock{};
    std::uint32_t price = 0;
    std::uint32_t time_in_force = MARKET_HOURS;
    Alpha<4> firm{};
    char display = 'Y';
    std::uint64_t order_reference_number = 0;
    char capacity = 'A';
    char intermarket_sweep_eligibility = 'N';
    std::uint32_t minimum_quantity = 0;
    char cross_type = 'N';
    // L live, D dead
    char order_state = 'L';
    char bbo_weight_indicator = ' ';

    constexpr auto fields(this auto& self)
    {
        return std::tie(
            self.timestamp, self.order_token, self.side, self.shares, self.stock, self.price,
            self.time_in_force, self.firm, self.display, self.order_reference_number, self.capacity,
            self.intermarket_sweep_eligibility, self.minimum_quantity, self.cross_type,
            self.order_state, self.bbo_weight_indicator);
    }
};

struct Replaced
{
    static constexpr char TYPE = 'U';
    std::uint64_t timestamp = 0;
    Token replacement_order_token{};
    char side = 'B';
    std::uint32_t shares = 0;
    Alpha<8> stock{};
    std::uint32_t price = 0;
    std::uint32_t time_in_force = MARKET_HOURS;
    Alpha<4> firm{};
    char display = 'Y';
    std::uint64_t order_reference_number = 0;
    char capacity = 'A';
    char intermarket_sweep_eligibility = 'N';
    std::uint32_t minimum_quantity = 0;
    char cross_type = 'N';
    char order_state = 'L';
    Token previous_order_token{};
    char bbo_weight_indicator = ' ';

    constexpr auto fields(this auto& self)
    {
        return std::tie(
            self.timestamp, self.replacement_order_token, self.side, self.shares, self.stock,
            self.price, self.time_in_force, self.firm, self.display, self.order_reference_number,
            self.capacity, self.intermarket_sweep_eligibility, self.minimum_quantity,
            self.cross_type, self.order_state, self.previous_order_token,
            self.bbo_weight_indicator);
    }
};

struct Canceled
{
    static constexpr char TYPE = 'C';
    std::uint64_t timestamp = 0;
    Token order_token{};
    std::uint32_t decrement_shares = 0;
    // U user requested, I immediate or cancel, T timeout, S supervisory, D regulatory
    char reason = 'U';

    constexpr auto fields(this auto& self)
    {
        return std::tie(self.timestamp, self.order_token, self.decrement_shares, self.reason);
    }
};

struct Executed
{
    static constexpr char TYPE = 'E';
    std::uint64_t timestamp = 0;
    Token order_token{};
    std::uint32_t executed_shares = 0;
    std::uint32_t execution_price = 0;
    // A added liquidity, R removed it, and many venue-specific codes
    char liquidity_flag = 'A';
    std::uint64_t match_number = 0;

    constexpr auto fields(this auto& self)
    {
        return std::tie(
            self.timestamp, self.order_token, self.executed_shares, self.execution_price,
            self.liquidity_flag, self.match_number);
    }
};

struct Rejected
{
    static constexpr char TYPE = 'J';
    std::uint64_t timestamp = 0;
    Token order_token{};
    // e.g. T test mode, H halted, S invalid stock, Z quantity, X price, O other
    char reason = 'O';

    constexpr auto fields(this auto& self)
    {
        return std::tie(self.timestamp, self.order_token, self.reason);
    }
};

// shortcut: no modify, broken trade, price correction, cancel pending or priority update
// messages; add them when a strategy sends or expects one
using Inbound = std::variant<EnterOrder, ReplaceOrder, CancelOrder>;
using Outbound = std::variant<SystemEvent, Accepted, Replaced, Canceled, Executed, Rejected>;

// one message body, without the SoupBinTCP framing
inline auto decode_inbound(std::string_view bytes) -> std::optional<Inbound>
{
    return decode_one_of<Inbound>(bytes);
}

inline auto decode_outbound(std::string_view bytes) -> std::optional<Outbound>
{
    return decode_one_of<Outbound>(bytes);
}

}  // namespace mirage::ouch
