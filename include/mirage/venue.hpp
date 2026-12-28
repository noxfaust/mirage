#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include "mirage/types.hpp"

namespace mirage
{

// a venue pack's venue.toml; instrument schedules are times of day until shifted onto a date
struct Venue
{
    std::string name{};
    // IANA name, e.g. "Europe/Paris"; schedule times are local to it
    std::string timezone = "UTC";
    std::uint64_t seed = 1;
    std::vector<Instrument> instruments{};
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
