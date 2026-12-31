#include "mirage/mapping.hpp"

#include <format>
#include <initializer_list>
#include <iterator>
#include <utility>

#include "config_reader.hpp"

namespace mirage
{

namespace
{

using namespace detail;

constexpr Name<Side> side_names[] = {
    {"buy", Side::BUY},
    {"sell", Side::SELL},
};

constexpr Name<OrderType> order_type_names[] = {
    {"limit", OrderType::LIMIT},
    {"market", OrderType::MARKET},
};

constexpr Name<TimeInForce> time_in_force_names[] = {
    {"day", TimeInForce::DAY},
    {"ioc", TimeInForce::IOC},
    {"fok", TimeInForce::FOK},
};

constexpr Name<RejectReason> reject_reason_names[] = {
    {"unknown_instrument", RejectReason::UNKNOWN_INSTRUMENT},
    {"unknown_order", RejectReason::UNKNOWN_ORDER},
    {"market_closed", RejectReason::MARKET_CLOSED},
    {"bad_price_tick", RejectReason::BAD_PRICE_TICK},
    {"bad_qty_lot", RejectReason::BAD_QTY_LOT},
    {"qty_out_of_range", RejectReason::QTY_OUT_OF_RANGE},
    {"price_out_of_band", RejectReason::PRICE_OUT_OF_BAND},
    {"order_type_not_allowed", RejectReason::ORDER_TYPE_NOT_ALLOWED},
    {"post_only_would_cross", RejectReason::POST_ONLY_WOULD_CROSS},
    {"injected", RejectReason::INJECTED},
    {"rate_limit", RejectReason::RATE_LIMIT},
};

constexpr Name<CancelReason> cancel_reason_names[] = {
    {"requested", CancelReason::REQUESTED},   {"unfilled", CancelReason::UNFILLED},
    {"self_trade", CancelReason::SELF_TRADE}, {"exchange", CancelReason::EXCHANGE},
    {"expired", CancelReason::EXPIRED},
};

struct CodeRules
{
    // codes that only go out can be shared, e.g. one code for every price problem
    bool unique = true;
    bool one_char = false;
};

// each key is an engine name; its value is one venue code or a list of them
template <typename Value, std::size_t N>
auto read_codes(
    ConfigReader& reader, const toml::node& node, std::string_view where,
    const Name<Value> (&names)[N], CodeRules rules = {}) -> CodeTable<Value>
{
    CodeTable<Value> table;
    auto codes = read_table(reader, node, where);
    if (!codes)
    {
        return table;
    }
    for (const auto& [key, value] : *codes)
    {
        auto name = std::ranges::find(names, key.str(), &Name<Value>::text);
        if (name == std::end(names))
        {
            reader.fail(
                value,
                std::format(
                    "unknown key \"{}\" in {}; use one of {}", key.str(), where, choices(names)));
            continue;
        }
        auto add = [&](const toml::node& item)
        {
            auto text = read<std::string>(reader, item, key.str());
            if (!text)
            {
                return;
            }
            if (text->empty())
            {
                reader.fail(item, std::format("{} must not be an empty code", key.str()));
            }
            else if (rules.one_char && text->size() != 1)
            {
                reader.fail(item, std::format("{} must be one character", key.str()));
            }
            else if (rules.unique && table.to_engine(*text))
            {
                reader.fail(item, std::format("code \"{}\" is used twice in {}", *text, where));
            }
            table.codes.push_back({.text = *text, .value = name->value});
        };
        if (auto array = value.as_array())
        {
            if (array->empty())
            {
                reader.fail(value, std::format("{} needs at least one code", key.str()));
            }
            for (const auto& item : *array)
            {
                add(item);
            }
        }
        else
        {
            add(value);
        }
    }
    return table;
}

auto read_protocol_codes(
    ConfigReader& reader, const toml::table& table, std::string_view protocol,
    std::initializer_list<std::string_view> tables) -> Codes
{
    check_keys(reader, table, tables, std::format("[{}]", protocol));
    Codes codes;
    // OUCH codes are single bytes, except time in force, which is a number
    bool one_char = protocol == "ouch";
    if (auto node = table.get("side"))
    {
        auto where = std::format("[{}.side]", protocol);
        codes.side = read_codes(reader, *node, where, side_names, {.one_char = one_char});
        // every report carries a side, so both need a code to send back
        if (!codes.side.to_venue(Side::BUY) || !codes.side.to_venue(Side::SELL))
        {
            reader.fail(*node, std::format("{} needs codes for both buy and sell", where));
        }
    }
    if (auto node = table.get("order_type"))
    {
        codes.order_type =
            read_codes(reader, *node, std::format("[{}.order_type]", protocol), order_type_names);
    }
    if (auto node = table.get("time_in_force"))
    {
        codes.time_in_force = read_codes(
            reader, *node, std::format("[{}.time_in_force]", protocol), time_in_force_names);
    }
    if (auto node = table.get("reject_reason"))
    {
        codes.reject_reason = read_codes(
            reader, *node, std::format("[{}.reject_reason]", protocol), reject_reason_names,
            {.unique = false, .one_char = one_char});
    }
    if (auto node = table.get("cancel_reason"))
    {
        codes.cancel_reason = read_codes(
            reader, *node, std::format("[{}.cancel_reason]", protocol), cancel_reason_names,
            {.unique = false, .one_char = one_char});
    }
    return codes;
}

}  // namespace

auto merged(Codes standard, const Codes& venue) -> Codes
{
    if (!venue.side.codes.empty())
    {
        standard.side = venue.side;
    }
    if (!venue.order_type.codes.empty())
    {
        standard.order_type = venue.order_type;
    }
    if (!venue.time_in_force.codes.empty())
    {
        standard.time_in_force = venue.time_in_force;
    }
    if (!venue.reject_reason.codes.empty())
    {
        standard.reject_reason = venue.reject_reason;
    }
    if (!venue.cancel_reason.codes.empty())
    {
        standard.cancel_reason = venue.cancel_reason;
    }
    return standard;
}

auto parse_mapping(std::string_view text, std::string_view source_name)
    -> std::expected<Mapping, ConfigError>
{
    auto parsed = parse_toml(text, source_name);
    if (!parsed)
    {
        return std::unexpected(std::move(parsed.error()));
    }
    ConfigReader reader;
    Mapping mapping;
    check_keys(reader, *parsed, {"fix", "ouch"}, "the file");
    if (auto node = parsed->get("fix"))
    {
        if (auto table = read_table(reader, *node, "fix"))
        {
            mapping.fix = read_protocol_codes(
                reader, *table, "fix", {"side", "order_type", "time_in_force", "reject_reason"});
        }
    }
    if (auto node = parsed->get("ouch"))
    {
        if (auto table = read_table(reader, *node, "ouch"))
        {
            mapping.ouch = read_protocol_codes(
                reader, *table, "ouch",
                {"side", "time_in_force", "reject_reason", "cancel_reason"});
        }
    }
    if (reader.error)
    {
        return std::unexpected(std::move(*reader.error));
    }
    return mapping;
}

}  // namespace mirage
