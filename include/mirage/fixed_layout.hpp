#pragma once

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

namespace mirage
{

// left-justified, space-padded text, as ITCH and OUCH send it
template <std::size_t N>
using Alpha = std::array<char, N>;

template <std::size_t N>
constexpr auto alpha(std::string_view text) -> Alpha<N>
{
    Alpha<N> result{};
    result.fill(' ');
    std::ranges::copy(text.substr(0, N), result.begin());
    return result;
}

template <std::size_t N>
constexpr auto trimmed(const Alpha<N>& text) -> std::string_view
{
    std::string_view view(text.data(), N);
    return view.substr(0, view.find_last_not_of(' ') + 1);
}

// ITCH timestamps: nanoseconds since midnight in 6 bytes
struct UInt48
{
    std::uint64_t value = 0;

    auto operator==(const UInt48&) const -> bool = default;
};

// a struct whose `fields()` ties its members in wire order
template <typename T>
concept has_fields = requires(T t) { t.fields(); };

// a whole message: a type byte, then its fields big-endian with no padding
template <typename Message>
concept fixed_layout = has_fields<Message> && requires {
    { Message::TYPE } -> std::convertible_to<char>;
};

namespace detail
{

template <typename Field>
constexpr auto wire_size() -> std::size_t
{
    if constexpr (has_fields<Field>)
    {
        Field field{};
        return std::apply(
            [](const auto&... fields)
            {
                return (wire_size<std::remove_cvref_t<decltype(fields)>>() + ... + 0);
            },
            field.fields());
    }
    else if constexpr (std::is_same_v<Field, UInt48>)
    {
        return 6;
    }
    else
    {
        return sizeof(Field);
    }
}

inline void put_uint(std::string& out, std::uint64_t value, std::size_t bytes)
{
    for (auto i = bytes; i-- > 0;)
    {
        out += static_cast<char>(value >> (8 * i));
    }
}

inline auto get_uint(std::string_view& in, std::size_t bytes) -> std::uint64_t
{
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < bytes; ++i)
    {
        value = value << 8 | static_cast<unsigned char>(in[i]);
    }
    in.remove_prefix(bytes);
    return value;
}

template <typename Field>
void put(std::string& out, const Field& field)
{
    if constexpr (has_fields<Field>)
    {
        std::apply(
            [&](const auto&... fields)
            {
                (put(out, fields), ...);
            },
            field.fields());
    }
    else if constexpr (std::is_same_v<Field, char>)
    {
        out += field;
    }
    else if constexpr (std::is_same_v<Field, UInt48>)
    {
        put_uint(out, field.value, 6);
    }
    else if constexpr (std::unsigned_integral<Field>)
    {
        put_uint(out, field, sizeof(Field));
    }
    else
    {
        out.append(field.data(), field.size());
    }
}

// the caller has checked `in` holds enough bytes
template <typename Field>
void get(std::string_view& in, Field& field)
{
    if constexpr (has_fields<Field>)
    {
        std::apply(
            [&](auto&... fields)
            {
                (get(in, fields), ...);
            },
            field.fields());
    }
    else if constexpr (std::is_same_v<Field, char>)
    {
        field = in.front();
        in.remove_prefix(1);
    }
    else if constexpr (std::is_same_v<Field, UInt48>)
    {
        field.value = get_uint(in, 6);
    }
    else if constexpr (std::unsigned_integral<Field>)
    {
        field = static_cast<Field>(get_uint(in, sizeof(Field)));
    }
    else
    {
        std::ranges::copy(in.substr(0, field.size()), field.begin());
        in.remove_prefix(field.size());
    }
}

}  // namespace detail

// bytes on the wire, type byte included
template <fixed_layout Message>
inline constexpr std::size_t size_of = 1 + detail::wire_size<Message>();

template <fixed_layout Message>
auto encode(const Message& message) -> std::string
{
    std::string out;
    out.reserve(size_of<Message>);
    out += Message::TYPE;
    detail::put(out, message);
    return out;
}

// nullopt unless `bytes` is exactly one `Message`
template <fixed_layout Message>
auto decode_as(std::string_view bytes) -> std::optional<Message>
{
    if (bytes.size() != size_of<Message> || bytes.front() != Message::TYPE)
    {
        return std::nullopt;
    }
    bytes.remove_prefix(1);
    Message message;
    detail::get(bytes, message);
    return message;
}

// the alternative whose type byte starts `bytes`; nullopt for unknown types or wrong lengths
template <typename Variant>
auto decode_one_of(std::string_view bytes) -> std::optional<Variant>
{
    return [&]<std::size_t... I>(std::index_sequence<I...>)
    {
        std::optional<Variant> result;
        ((result = decode_as<std::variant_alternative_t<I, Variant>>(bytes), result.has_value()) ||
         ...);
        return result;
    }(std::make_index_sequence<std::variant_size_v<Variant>>{});
}

}  // namespace mirage
