#pragma once

#include <cassert>
#include <format>
#include <print>
#include <ranges>
#include <source_location>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "mirage/engine.hpp"
#include "mirage/fix/message.hpp"

namespace mirage::test
{
template <typename T>
inline auto show(const T& value) -> std::string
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

// printed with any failure, e.g. the seed and step of a randomised test
inline std::string failure_context;

template <typename T>
inline void expect(
    const T& got, const T& want, std::source_location where = std::source_location::current())
{
    if (got != want)
    {
        std::println(stderr, "line {}: want {} got {}", where.line(), show(want), show(got));
        if (!failure_context.empty())
        {
            std::println(stderr, "while {}", failure_context);
        }
        assert(false);
    }
}

inline constexpr InstrumentId ES = 1;
inline constexpr TraderId ALICE = 1;
inline constexpr TraderId BOB = 2;

inline auto es_engine(Instrument overrides = {}) -> Engine
{
    overrides.id = ES;
    overrides.symbol = "ESZ6";
    overrides.tick_table = {{.tick = 25}};
    return Engine({overrides});
}

inline auto limit(
    TraderId trader, Side side, Price price, Qty qty, TimeInForce tif = TimeInForce::DAY) -> Request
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

inline auto types(const Output& out) -> std::vector<ExecType>
{
    std::vector<ExecType> result;
    for (const auto& e : out.execs)
    {
        result.push_back(e.type);
    }
    return result;
}

inline auto order_id(const Output& out) -> OrderId
{
    return out.execs.front().order_id;
}

inline auto decoded(std::string_view bytes) -> std::vector<fix::Message>
{
    std::vector<fix::Message> result;
    while (!bytes.empty())
    {
        auto frame = fix::decode(bytes);
        expect(frame.status, fix::FrameStatus::OK);
        result.push_back(frame.message);
        bytes.remove_prefix(frame.consumed);
    }
    return result;
}

inline auto msg_types(const std::vector<fix::Message>& messages) -> std::vector<std::string>
{
    std::vector<std::string> result;
    for (const auto& m : messages)
    {
        result.push_back(m.type);
    }
    return result;
}

inline auto seq_of(const fix::Message& m) -> std::int64_t
{
    return fix::find_int(m, 34).value_or(-1);
}

}  // namespace mirage::test
