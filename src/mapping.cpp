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

// each key is an engine name; its value is one venue code or a list of them
template <typename Value, std::size_t N>
auto read_codes(
    ConfigReader& reader, const toml::node& node, std::string_view where,
    const Name<Value> (&names)[N]) -> CodeTable<Value>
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
            else if (table.to_engine(*text))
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
    if (auto node = table.get("side"))
    {
        auto where = std::format("[{}.side]", protocol);
        codes.side = read_codes(reader, *node, where, side_names);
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
            mapping.fix =
                read_protocol_codes(reader, *table, "fix", {"side", "order_type", "time_in_force"});
        }
    }
    if (auto node = parsed->get("ouch"))
    {
        if (auto table = read_table(reader, *node, "ouch"))
        {
            mapping.ouch = read_protocol_codes(reader, *table, "ouch", {"side", "time_in_force"});
        }
    }
    if (reader.error)
    {
        return std::unexpected(std::move(*reader.error));
    }
    return mapping;
}

}  // namespace mirage
