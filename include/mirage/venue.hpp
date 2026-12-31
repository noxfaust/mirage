#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mirage/types.hpp"

namespace mirage
{

struct FixSettings
{
    std::string comp_id = "MIRAGE";
    // localhost by default, so nothing is exposed unless asked for
    std::string host = "127.0.0.1";
    // 0 picks a free port
    int port = 9878;
};

struct OuchSettings
{
    // the SoupBinTCP session id clients see
    std::string session = "1";
    std::string host = "127.0.0.1";
    int port = 9879;
};

struct FeedSettings
{
    // only "itch" and "moldudp64" for now; the parser refuses anything else
    std::string codec = "itch";
    std::string framing = "moldudp64";
    // the MoldUDP64 session clients see
    std::string session = "FEED";
    // a multicast group or one host
    std::string host = "127.0.0.1";
    int port = 9880;
    // resend requests come in unicast, so this can't be a multicast group
    std::string resend_host = "127.0.0.1";
    int resend_port = 9881;
};

// instrument schedules are times of day until instruments_for_day puts them on a date
struct Venue
{
    std::string name{};
    // IANA name, e.g. "Europe/Paris"; schedule times are local to it
    std::string timezone = "UTC";
    std::uint64_t seed = 1;
    std::vector<Instrument> instruments{};
    std::optional<FixSettings> fix{};
    std::optional<OuchSettings> ouch{};
    std::optional<FeedSettings> feed{};
};

// line and column are 1 based; 0 means the error has no position in the file
struct ConfigError
{
    std::string message{};
    std::size_t line = 0;
    std::size_t column = 0;
};

auto parse_venue(std::string_view text, std::string_view source_name)
    -> std::expected<Venue, ConfigError>;

auto instruments_for_day(const Venue& venue, Ns midnight) -> std::vector<Instrument>;

}  // namespace mirage
