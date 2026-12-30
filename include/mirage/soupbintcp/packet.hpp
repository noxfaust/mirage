#pragma once

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "mirage/fixed_layout.hpp"

// NASDAQ SoupBinTCP 4.0: every packet is a 2 byte big-endian length, then a type byte and payload
namespace mirage::soupbintcp
{

// client to server
inline constexpr char UNSEQUENCED_DATA = 'U';
inline constexpr char CLIENT_HEARTBEAT = 'R';
inline constexpr char LOGOUT_REQUEST = 'O';

// server to client
inline constexpr char SEQUENCED_DATA = 'S';
inline constexpr char SERVER_HEARTBEAT = 'H';
inline constexpr char END_OF_SESSION = 'Z';

// session ids and numbers in login messages are right-aligned and padded with spaces
template <std::size_t N>
auto right_aligned(std::string_view text) -> Alpha<N>
{
    Alpha<N> result{};
    result.fill(' ');
    text = text.substr(0, N);
    std::ranges::copy(text, result.end() - text.size());
    return result;
}

template <std::size_t N>
auto numeric(std::uint64_t value) -> Alpha<N>
{
    return right_aligned<N>(std::to_string(value));
}

// without the padding on either side
inline auto stripped(std::string_view text) -> std::string_view
{
    auto begin = text.find_first_not_of(' ');
    if (begin == std::string_view::npos)
    {
        return {};
    }
    return text.substr(begin, text.find_last_not_of(' ') + 1 - begin);
}

// blank counts as 0
template <std::size_t N>
auto parse_numeric(const Alpha<N>& field) -> std::optional<std::uint64_t>
{
    auto text = stripped({field.data(), N});
    std::uint64_t value = 0;
    auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (!text.empty() && (error != std::errc{} || end != text.data() + text.size()))
    {
        return std::nullopt;
    }
    return value;
}

struct LoginRequest
{
    static constexpr char TYPE = 'L';
    Alpha<6> username{};
    Alpha<10> password{};
    // blank asks for the current session
    Alpha<10> requested_session{};
    // the next message the client wants; 0 means only new ones
    Alpha<20> requested_sequence_number{};

    constexpr auto fields(this auto& self)
    {
        return std::tie(
            self.username, self.password, self.requested_session, self.requested_sequence_number);
    }
};

struct LoginAccepted
{
    static constexpr char TYPE = 'A';
    // right-aligned, unlike other text
    Alpha<10> session{};
    // the number of the next sequenced message
    Alpha<20> sequence_number{};

    constexpr auto fields(this auto& self)
    {
        return std::tie(self.session, self.sequence_number);
    }
};

struct LoginRejected
{
    static constexpr char TYPE = 'J';
    // A not authorized, S session not available
    char reason = 'A';

    constexpr auto fields(this auto& self)
    {
        return std::tie(self.reason);
    }
};

// prepends the length to a type byte and payload
inline auto frame(std::string_view body) -> std::string
{
    std::string packet;
    detail::put_uint(packet, body.size(), 2);
    packet += body;
    return packet;
}

inline auto frame(char type, std::string_view payload = {}) -> std::string
{
    return frame(std::string(1, type) + std::string(payload));
}

struct Unframed
{
    std::size_t consumed = 0;
    // type byte and payload; empty for a zero length packet
    std::string_view body{};
};

// nullopt until `buffer` holds a whole packet
inline auto unframe(std::string_view buffer) -> std::optional<Unframed>
{
    if (buffer.size() < 2)
    {
        return std::nullopt;
    }
    auto length = detail::get_uint(buffer, 2);
    if (buffer.size() < length)
    {
        return std::nullopt;
    }
    return Unframed{.consumed = 2 + length, .body = buffer.substr(0, length)};
}

}  // namespace mirage::soupbintcp
