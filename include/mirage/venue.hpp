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

// where FIX clients connect
struct FixSettings
{
    std::string comp_id = "MIRAGE";
    // localhost by default, so nothing is exposed unless asked for
    std::string host = "127.0.0.1";
    // 0 picks a free port
    int port = 9878;
};

// a venue pack's venue.toml; instrument schedules are times of day until shifted onto a date
struct Venue
{
    std::string name{};
    // IANA name, e.g. "Europe/Paris"; schedule times are local to it
    std::string timezone = "UTC";
    std::uint64_t seed = 1;
    std::vector<Instrument> instruments{};
    // set when the pack has a [fix] table
    std::optional<FixSettings> fix{};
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

// the instruments with schedules moved from time of day onto the day starting at `midnight`
auto instruments_for_day(const Venue& venue, Ns midnight) -> std::vector<Instrument>;

}  // namespace mirage
