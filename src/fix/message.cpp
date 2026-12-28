#include "mirage/fix/message.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <format>

namespace mirage::fix
{

namespace
{

// bigger bodies are treated as garbage rather than buffered forever
constexpr std::size_t max_body_length = 1 << 20;
// "10=" + 3 digits + SOH
constexpr std::size_t trailer_length = 7;

auto to_int(std::string_view text) -> std::optional<std::int64_t>
{
    std::int64_t value = 0;
    auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || text.empty())
    {
        return std::nullopt;
    }
    return value;
}

auto checksum(std::string_view bytes) -> unsigned
{
    unsigned sum = 0;
    for (unsigned char c : bytes)
    {
        sum += c;
    }
    return sum % 256;
}

// skips to the next message start, so one bad message does not swallow the ones after it
auto garbled(std::string_view buffer) -> Frame
{
    auto next = buffer.find(
        "\x01"
        "8=");
    return {
        .status = FrameStatus::GARBLED,
        .consumed = next == std::string_view::npos ? buffer.size() : next + 1,
    };
}

// reads "tag=value<SOH>" at `pos`; nullopt if there is no complete field there
auto field_at(std::string_view buffer, std::size_t pos)
    -> std::optional<std::pair<std::string_view, std::string_view>>
{
    auto end = buffer.find(SOH, pos);
    if (end == std::string_view::npos)
    {
        return std::nullopt;
    }
    auto field = buffer.substr(pos, end - pos);
    auto equals = field.find('=');
    if (equals == std::string_view::npos)
    {
        return std::nullopt;
    }
    return std::pair{field.substr(0, equals), field.substr(equals + 1)};
}

}  // namespace

auto find(const Message& message, int tag) -> std::optional<std::string_view>
{
    for (const auto& field : message.fields)
    {
        if (field.tag == tag)
        {
            return field.value;
        }
    }
    return std::nullopt;
}

auto find_int(const Message& message, int tag) -> std::optional<std::int64_t>
{
    auto value = find(message, tag);
    return value ? to_int(*value) : std::nullopt;
}

auto encode(std::string_view begin_string, const Message& message) -> std::string
{
    std::string body = std::format("35={}{}", message.type, SOH);
    for (const auto& field : message.fields)
    {
        body += std::format("{}={}{}", field.tag, field.value, SOH);
    }
    auto head = std::format("8={}{}9={}{}", begin_string, SOH, body.size(), SOH);
    auto bytes = head + body;
    return bytes + std::format("10={:03}{}", checksum(bytes), SOH);
}

auto decode(std::string_view buffer) -> Frame
{
    if (buffer.empty())
    {
        return {};
    }
    if (!buffer.starts_with("8=") && !std::string_view("8=").starts_with(buffer))
    {
        return garbled(buffer);
    }
    auto begin = field_at(buffer, 0);
    if (!begin)
    {
        // a sane BeginString is short, so a long run without SOH is garbage
        return buffer.size() > 32 ? garbled(buffer) : Frame{};
    }
    auto length_pos = begin->first.size() + begin->second.size() + 2;
    auto length = field_at(buffer, length_pos);
    if (!length)
    {
        return buffer.size() - length_pos > 16 ? garbled(buffer) : Frame{};
    }
    auto body_length = to_int(length->second);
    if (length->first != "9" || !body_length || *body_length < 0 ||
        static_cast<std::size_t>(*body_length) > max_body_length)
    {
        return garbled(buffer);
    }
    auto body_pos = length_pos + length->first.size() + length->second.size() + 2;
    auto trailer_pos = body_pos + static_cast<std::size_t>(*body_length);
    if (buffer.size() < trailer_pos + trailer_length)
    {
        return {};
    }
    auto trailer = field_at(buffer, trailer_pos);
    auto sum = trailer ? to_int(trailer->second) : std::nullopt;
    if (!trailer || trailer->first != "10" || trailer->second.size() != 3 || !sum ||
        static_cast<unsigned>(*sum) != checksum(buffer.substr(0, trailer_pos)))
    {
        return garbled(buffer);
    }

    Frame frame{
        .status = FrameStatus::OK,
        .consumed = trailer_pos + trailer_length,
        .begin_string = std::string(begin->second),
    };
    for (auto pos = body_pos; pos < trailer_pos;)
    {
        auto field = field_at(buffer.substr(0, trailer_pos), pos);
        auto tag = field ? to_int(field->first) : std::nullopt;
        if (!tag || *tag <= 0)
        {
            return garbled(buffer);
        }
        pos += field->first.size() + field->second.size() + 2;
        if (frame.message.type.empty() && *tag != 35)
        {
            return garbled(buffer);
        }
        if (*tag == 35 && frame.message.type.empty())
        {
            frame.message.type = std::string(field->second);
            continue;
        }
        frame.message.fields.push_back(
            {.tag = static_cast<int>(*tag), .value = std::string(field->second)});
    }
    if (frame.message.type.empty())
    {
        return garbled(buffer);
    }
    return frame;
}

auto format_price(Price price, int decimals) -> std::string
{
    if (decimals <= 0)
    {
        return std::to_string(price);
    }
    auto digits = std::to_string(price < 0 ? -price : price);
    if (digits.size() <= static_cast<std::size_t>(decimals))
    {
        digits.insert(0, static_cast<std::size_t>(decimals) - digits.size() + 1, '0');
    }
    digits.insert(digits.size() - static_cast<std::size_t>(decimals), 1, '.');
    return price < 0 ? "-" + digits : digits;
}

auto parse_price(std::string_view text, int decimals) -> std::optional<Price>
{
    bool negative = text.starts_with('-');
    if (negative)
    {
        text.remove_prefix(1);
    }
    auto dot = text.find('.');
    auto whole = text.substr(0, dot);
    auto fraction = dot == std::string_view::npos ? std::string_view{} : text.substr(dot + 1);
    // extra decimal places are fine only if they are zeros: 125.050 is 125.05
    while (fraction.size() > static_cast<std::size_t>(std::max(decimals, 0)) &&
           fraction.ends_with('0'))
    {
        fraction.remove_suffix(1);
    }
    bool digits_only = std::ranges::all_of(
        whole,
        [](char c)
        {
            return c >= '0' && c <= '9';
        });
    bool fraction_digits = std::ranges::all_of(
        fraction,
        [](char c)
        {
            return c >= '0' && c <= '9';
        });
    if (whole.empty() || !digits_only || !fraction_digits ||
        fraction.size() > static_cast<std::size_t>(std::max(decimals, 0)) ||
        whole.size() + static_cast<std::size_t>(decimals) > 18)
    {
        return std::nullopt;
    }
    std::string scaled(whole);
    scaled += fraction;
    scaled.append(static_cast<std::size_t>(std::max(decimals, 0)) - fraction.size(), '0');
    auto value = to_int(scaled);
    if (!value)
    {
        return std::nullopt;
    }
    return negative ? -*value : *value;
}

auto format_time(Ns time) -> std::string
{
    using namespace std::chrono;
    return std::format(
        "{:%Y%m%d-%H:%M:%S}", sys_time<milliseconds>(milliseconds(time / 1'000'000)));
}

}  // namespace mirage::fix
