#pragma once

#include <algorithm>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mirage/types.hpp"
#include "mirage/venue.hpp"

namespace mirage
{

template <typename Value>
struct Code
{
    std::string text{};
    Value value{};
};

// a venue's codes for one engine enum; several codes can share a value, and the first one is
// what the venue gets back
template <typename Value>
struct CodeTable
{
    std::vector<Code<Value>> codes{};

    auto to_engine(std::string_view text) const -> std::optional<Value>
    {
        auto code = std::ranges::find(codes, text, &Code<Value>::text);
        return code == codes.end() ? std::nullopt : std::optional(code->value);
    }

    auto to_venue(Value value) const -> std::optional<std::string_view>
    {
        auto code = std::ranges::find(codes, value, &Code<Value>::value);
        return code == codes.end() ? std::nullopt : std::optional<std::string_view>(code->text);
    }
};

// one protocol's codes; a codec starts from its protocol's standard codes and `merged` swaps in
// the tables a venue sets
struct Codes
{
    CodeTable<Side> side{};
    CodeTable<OrderType> order_type{};
    CodeTable<TimeInForce> time_in_force{};
    // reasons only go out; one without a code gets the protocol's catch-all
    CodeTable<RejectReason> reject_reason{};
    CodeTable<CancelReason> cancel_reason{};
};

// a venue pack's mapping.toml
struct Mapping
{
    // no cancel reasons: FIX only says why in free text
    Codes fix{};
    // no order types: OUCH orders are always limit orders
    Codes ouch{};
};

auto merged(Codes standard, const Codes& venue) -> Codes;

auto parse_mapping(std::string_view text, std::string_view source_name)
    -> std::expected<Mapping, ConfigError>;

}  // namespace mirage
