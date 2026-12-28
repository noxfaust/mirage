#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mirage/types.hpp"

namespace mirage::fix
{

inline constexpr char SOH = '\x01';

struct Field
{
    int tag = 0;
    std::string value{};
};

// one FIX message without its framing tags (8, 9 and 10); `type` is tag 35
struct Message
{
    std::string type{};
    std::vector<Field> fields{};
};

auto find(const Message& message, int tag) -> std::optional<std::string_view>;
// nullopt if the tag is missing or not a whole number
auto find_int(const Message& message, int tag) -> std::optional<std::int64_t>;

// the wire bytes: 8, 9, 35, the fields in order, then 10
auto encode(std::string_view begin_string, const Message& message) -> std::string;

enum class FrameStatus
{
    // wait for more bytes
    INCOMPLETE,
    // drop `consumed` bytes: bad framing or checksum, as FIX says to ignore such messages
    GARBLED,
    OK,
};

struct Frame
{
    FrameStatus status = FrameStatus::INCOMPLETE;
    std::size_t consumed = 0;
    std::string begin_string{};
    Message message{};
};

// reads the first message at the start of `buffer`
auto decode(std::string_view buffer) -> Frame;

// engine prices are integers with `decimals` implied decimal places; FIX prices are decimal text
auto format_price(Price price, int decimals) -> std::string;
// nullopt for bad text or more precision than `decimals` allows
auto parse_price(std::string_view text, int decimals) -> std::optional<Price>;
// UTCTimestamp with milliseconds, e.g. 20261229-09:00:00.000
auto format_time(Ns time) -> std::string;

}  // namespace mirage::fix
