#include "mirage/mapping.hpp"

#include <fstream>
#include <sstream>

#include "mirage/fix/gateway.hpp"
#include "mirage/ouch/gateway.hpp"
#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

namespace
{

auto read_text(const std::string& path) -> std::string
{
    std::ifstream file(path);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

// the error a mapping produces, as "line: message", or "ok"
auto mapping_error(std::string_view text) -> std::string
{
    auto mapping = parse_mapping(text, "mapping.toml");
    if (mapping)
    {
        return "ok";
    }
    return std::format("{}: {}", mapping.error().line, mapping.error().message);
}

}  // namespace

int main()
{
    // the example pack's sell short codes all mean sell, and plain 2 is what goes back
    {
        auto mapping = parse_mapping(
            read_text(MIRAGE_SOURCE_DIR "/venues/example/mapping.toml"), "mapping.toml");
        expect(mapping.has_value(), true);
        auto codes = merged(fix::standard_codes(), mapping->fix);
        expect(codes.side.to_engine("5"), std::optional(Side::SELL));
        expect(codes.side.to_engine("6"), std::optional(Side::SELL));
        expect(codes.side.to_engine("7"), std::optional<Side>());
        expect(codes.side.to_venue(Side::SELL), std::optional<std::string_view>("2"));
        // tables the venue leaves out keep the standard codes
        expect(codes.order_type.to_engine("2"), std::optional(OrderType::LIMIT));
        expect(codes.time_in_force.to_engine("3"), std::optional(TimeInForce::IOC));
    }

    // a venue that only takes day orders, under its own codes
    {
        auto mapping = parse_mapping("[fix.time_in_force]\nday = \"D\"\n", "mapping.toml");
        auto codes = merged(fix::standard_codes(), mapping->fix);
        expect(codes.time_in_force.to_engine("D"), std::optional(TimeInForce::DAY));
        expect(codes.time_in_force.to_engine("3"), std::optional<TimeInForce>());
    }

    // OUCH time in force is a number of seconds, mapped as its decimal text
    {
        auto mapping = parse_mapping("[ouch.time_in_force]\nday = \"99998\"\n", "mapping.toml");
        auto codes = merged(ouch::standard_codes(), mapping->ouch);
        expect(codes.time_in_force.to_engine("99998"), std::optional(TimeInForce::DAY));
        expect(codes.time_in_force.to_engine("0"), std::optional<TimeInForce>());
        expect(codes.side.to_engine("T"), std::optional(Side::SELL));
    }

    // reasons can share a code, and ones left out fall back to the gateway's catch-all
    {
        auto mapping = parse_mapping(
            "[ouch.reject_reason]\nbad_price_tick = \"P\"\nprice_out_of_band = \"P\"\n"
            "[ouch.cancel_reason]\nexpired = \"D\"\n",
            "mapping.toml");
        expect(mapping.has_value(), true);
        auto codes = merged(ouch::standard_codes(), mapping->ouch);
        expect(
            codes.reject_reason.to_venue(RejectReason::PRICE_OUT_OF_BAND),
            std::optional<std::string_view>("P"));
        expect(
            codes.reject_reason.to_venue(RejectReason::MARKET_CLOSED),
            std::optional<std::string_view>());
        expect(
            codes.cancel_reason.to_venue(CancelReason::EXPIRED),
            std::optional<std::string_view>("D"));
    }

    // mistakes are reported at their line
    {
        expect(mapping_error(""), std::string("ok"));
        expect(
            mapping_error("[itch.side]\nbuy = \"B\"\n"),
            std::string("1: unknown key \"itch\" in the file"));
        expect(
            mapping_error("[ouch.order_type]\nlimit = \"L\"\n"),
            std::string("1: unknown key \"order_type\" in [ouch]"));
        expect(
            mapping_error("[fix.side]\nbuy = \"1\"\nshort = \"5\"\n"),
            std::string("3: unknown key \"short\" in [fix.side]; use one of \"buy\", \"sell\""));
        expect(
            mapping_error("[fix.side]\nbuy = \"1\"\nsell = \"1\"\n"),
            std::string("3: code \"1\" is used twice in [fix.side]"));
        expect(
            mapping_error("[fix.side]\nbuy = \"1\"\n"),
            std::string("1: [fix.side] needs codes for both buy and sell"));
        expect(
            mapping_error("[fix.order_type]\nlimit = []\n"),
            std::string("2: limit needs at least one code"));
        expect(
            mapping_error("[fix.cancel_reason]\nexpired = \"C\"\n"),
            std::string("1: unknown key \"cancel_reason\" in [fix]"));
        expect(
            mapping_error("[ouch.reject_reason]\nmarket_closed = \"CL\"\n"),
            std::string("2: market_closed must be one character"));
        expect(
            mapping_error("[fix.order_type]\nlimit = 2\n"),
            std::string("2: limit must be a string"));
    }

    std::println("mapping tests passed");
}
