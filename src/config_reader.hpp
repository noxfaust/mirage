#pragma once

#include <algorithm>
#include <expected>
#include <format>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <toml++/toml.hpp>
#include <type_traits>
#include <utility>

#include "mirage/venue.hpp"

// shared by the venue pack's TOML files
namespace mirage::detail
{

inline auto parse_toml(std::string_view text, std::string_view source_name)
    -> std::expected<toml::table, ConfigError>
{
    auto parsed = toml::parse(text, source_name);
    if (!parsed)
    {
        const auto& error = parsed.error();
        return std::unexpected(
            ConfigError{
                .message = std::string(error.description()),
                .line = error.source().begin.line,
                .column = error.source().begin.column,
            });
    }
    return std::move(parsed.table());
}

template <typename E>
struct Name
{
    std::string_view text;
    E value;
};

// keeps the first error only: later ones are usually knock-on effects of it
struct ConfigReader
{
    std::optional<ConfigError> error{};

    void fail(const toml::node& node, std::string message)
    {
        if (error)
        {
            return;
        }
        error = ConfigError{
            .message = std::move(message),
            .line = node.source().begin.line,
            .column = node.source().begin.column,
        };
    }
};

template <typename T>
constexpr auto type_name() -> std::string_view
{
    if constexpr (std::is_same_v<T, std::string>)
    {
        return "a string";
    }
    else if constexpr (std::is_same_v<T, bool>)
    {
        return "true or false";
    }
    else if constexpr (std::is_same_v<T, toml::time>)
    {
        return "a time of day like 09:00:00";
    }
    else
    {
        return "an integer";
    }
}

template <typename T>
inline auto read(ConfigReader& reader, const toml::node& node, std::string_view key)
    -> std::optional<T>
{
    auto value = node.value_exact<T>();
    if (!value)
    {
        reader.fail(node, std::format("{} must be {}", key, type_name<T>()));
    }
    return value;
}

// "a", "b", "c"
template <typename E, std::size_t N>
inline auto choices(const Name<E> (&names)[N]) -> std::string
{
    std::string text;
    for (const auto& name : names)
    {
        text += std::format("{}\"{}\"", text.empty() ? "" : ", ", name.text);
    }
    return text;
}

template <typename E, std::size_t N>
inline auto read_enum(
    ConfigReader& reader, const toml::node& node, std::string_view key, const Name<E> (&names)[N])
    -> std::optional<E>
{
    auto text = read<std::string>(reader, node, key);
    if (!text)
    {
        return std::nullopt;
    }
    for (const auto& name : names)
    {
        if (name.text == *text)
        {
            return name.value;
        }
    }
    reader.fail(node, std::format("unknown {} \"{}\"; use one of {}", key, *text, choices(names)));
    return std::nullopt;
}

inline auto read_table(ConfigReader& reader, const toml::node& node, std::string_view key)
    -> const toml::table*
{
    auto table = node.as_table();
    if (!table)
    {
        reader.fail(node, std::format("{} must be a table", key));
    }
    return table;
}

inline auto read_array(ConfigReader& reader, const toml::node& node, std::string_view key)
    -> const toml::array*
{
    auto array = node.as_array();
    if (!array)
    {
        reader.fail(node, std::format("{} must be an array", key));
    }
    return array;
}

inline void check_keys(
    ConfigReader& reader, const toml::table& table, std::initializer_list<std::string_view> allowed,
    std::string_view where)
{
    for (const auto& [key, node] : table)
    {
        if (std::ranges::find(allowed, key.str()) == allowed.end())
        {
            reader.fail(node, std::format("unknown key \"{}\" in {}", key.str(), where));
        }
    }
}
}  // namespace mirage::detail
