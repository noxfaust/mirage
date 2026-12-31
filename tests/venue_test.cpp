#include "mirage/venue.hpp"

#include <fstream>
#include <sstream>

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

// the error a config produces, as "line: message", or "ok"
auto config_error(std::string_view text) -> std::string
{
    auto venue = parse_venue(text, "test.toml");
    if (venue)
    {
        return "ok";
    }
    return std::format("{}: {}", venue.error().line, venue.error().message);
}

}  // namespace

int main()
{
    constexpr Ns hour = 3600 * 1'000'000'000LL;

    {
        auto venue =
            parse_venue(read_text(MIRAGE_SOURCE_DIR "/venues/example/venue.toml"), "venue.toml");
        if (!venue)
        {
            std::println(stderr, "{}: {}", venue.error().line, venue.error().message);
        }
        expect(venue.has_value(), true);
        expect(venue->name, std::string("example"));
        expect(venue->timezone, std::string("Europe/Paris"));
        expect(venue->seed, std::uint64_t{42});
        expect(venue->fix.has_value(), true);
        expect(venue->fix->port, 9878);
        expect(venue->fix->comp_id, std::string("MIRAGE"));
        expect(venue->ouch.has_value(), true);
        expect(venue->ouch->port, 9879);
        expect(venue->ouch->session, std::string("1"));
        expect(venue->feed.has_value(), true);
        expect(venue->feed->codec, std::string("itch"));
        expect(venue->feed->framing, std::string("moldudp64"));
        expect(venue->feed->session, std::string("FEED"));
        expect(venue->feed->port, 9880);
        expect(venue->feed->resend_port, 9881);
        expect(venue->feed->resend_host, std::string("127.0.0.1"));
        expect(venue->instruments.size(), std::size_t{2});
        const auto& acme = venue->instruments[0];
        const auto& globex = venue->instruments[1];
        expect(acme.symbol, std::string("ACME"));
        expect(acme.tick_table.size(), std::size_t{3});
        expect(acme.tick_table[1].tick, Price{5});
        expect(acme.lot_size, Qty{1});
        expect(acme.price_decimals, 2);
        expect(acme.initial_status, TradingStatus::CLOSED);
        expect(acme.static_limit.action, LimitAction::AUCTION);
        expect(acme.static_limit.duration, Ns{300'000'000'000});
        expect(acme.schedule.size(), std::size_t{4});
        expect(acme.schedule[1].at, 9 * hour);
        expect(acme.schedule[1].status, TradingStatus::CONTINUOUS);
        expect(globex.lot_size, Qty{10});
        expect(globex.static_limit.action, LimitAction::REJECT);
        expect(globex.static_limit.bps, std::int64_t{1500});
        expect(globex.dynamic_limit.bps, std::int64_t{200});
    }

    {
        auto venue = parse_venue(
            "[venue]\nname = \"x\"\n"
            "[[instrument]]\nid = 1\nsymbol = \"A\"\ninitial_status = \"closed\"\n"
            "schedule = [{ at = 09:00:00, status = \"continuous\" }]\n",
            "test.toml");
        expect(venue.has_value(), true);
        constexpr Ns day = 1'000 * hour;
        auto instruments = instruments_for_day(*venue, day);
        expect(instruments[0].schedule[0].at, day + 9 * hour);
        Engine engine(instruments);
        engine.advance(day + 9 * hour - 1);
        expect(engine.status(1), std::optional{TradingStatus::CLOSED});
        engine.advance(day + 9 * hour);
        expect(engine.status(1), std::optional{TradingStatus::CONTINUOUS});
    }

    constexpr std::string_view head = "[venue]\nname = \"x\"\n";

    // a SoupBinTCP session id has room for 10 characters
    expect(
        config_error(
            std::string(head) +
            "[ouch]\nsession = \"ELEVENCHARS\"\n[[instrument]]\nid = 1\nsymbol = \"A\"\n"),
        std::string("4: session must be 1 to 10 characters"));

    // the feed: codec, framing and where it goes
    {
        auto feed = [&](std::string_view table)
        {
            return std::string(head) + std::string(table) +
                   "[[instrument]]\nid = 1\nsymbol = \"A\"\n";
        };
        auto venue = parse_venue(
            feed(
                "[feed]\ncodec = \"itch\"\nframing = \"moldudp64\"\nsession = \"F1\"\n"
                "host = \"239.1.1.1\"\nport = 5000\nresend_host = \"10.0.0.5\"\nresend_port = "
                "5001\n"),
            "test.toml");
        expect(venue.has_value(), true);
        expect(venue->feed->session, std::string("F1"));
        expect(venue->feed->host, std::string("239.1.1.1"));
        expect(venue->feed->port, 5000);
        expect(venue->feed->resend_port, 5001);
        // resends come in unicast, so they can't share a multicast feed's address
        expect(venue->feed->resend_host, std::string("10.0.0.5"));
        expect(parse_venue(feed(""), "test.toml")->feed.has_value(), false);
        expect(
            config_error(feed("[feed]\ncodec = \"sbe\"\n")),
            std::string("4: unknown codec \"sbe\"; use one of \"itch\""));
        expect(
            config_error(feed("[feed]\nframing = \"udp\"\n")),
            std::string("4: unknown framing \"udp\"; use one of \"moldudp64\""));
        expect(
            config_error(feed("[feed]\nsession = \"ELEVENCHARS\"\n")),
            std::string("4: session must be 1 to 10 characters"));
        expect(
            config_error(feed("[feed]\nresend_port = 70000\n")),
            std::string("4: resend_port must be between 0 and 65535"));
        expect(
            config_error(feed("[feed]\nmulticast = 1\n")),
            std::string("4: unknown key \"multicast\" in [feed]"));
    }

    // typos are errors, not silently ignored, and point at the right line
    expect(
        config_error(
            std::string(head) + "[[instrument]]\nid = 1\nsymbol = \"A\"\nstatik_limit = {}\n"),
        std::string("6: unknown key \"statik_limit\" in [[instrument]]"));
    expect(
        config_error(
            std::string(head) +
            "[defaults]\nsymbol = \"A\"\n[[instrument]]\nid = 1\nsymbol = \"A\"\n"),
        std::string("4: unknown key \"symbol\" in [defaults]"));
    expect(
        config_error(
            std::string(head) + "[[instrument]]\nid = 1\nsymbol = \"A\"\nstatic_limit = { bps = 1, "
                                "actoin = \"halt\" }\n"),
        std::string("6: unknown key \"actoin\" in static_limit"));

    expect(
        config_error(
            std::string(head) + "[[instrument]]\nid = 1\nsymbol = \"A\"\nstp = \"never\"\n"),
        std::string(
            "6: unknown stp \"never\"; use one of \"none\", \"cancel_resting\", "
            "\"cancel_aggressor\""));
    expect(
        config_error(
            std::string(head) + "[[instrument]]\nid = 1\nsymbol = \"A\"\nlot_size = \"10\"\n"),
        std::string("6: lot_size must be an integer"));
    expect(
        config_error(
            std::string(head) + "[[instrument]]\nid = 1\nsymbol = \"A\"\nschedule = [{ at = "
                                "\"09:00\", status = \"auction\" }]\n"),
        std::string("6: at must be a time of day like 09:00:00"));
    expect(
        config_error(
            std::string(head) + "[[instrument]]\nid = 1\nsymbol = \"A\"\ntick_table = [{ from = "
                                "100, tick = 5 }, { from = 0, tick = 1 }]\n"),
        std::string("6: tick_table must be sorted by from, lowest first"));
    expect(
        config_error(
            std::string(head) +
            "[[instrument]]\nid = 1\nsymbol = \"A\"\nmin_qty = 10\nmax_qty = 5\n"),
        std::string("3: lot_size and min_qty must be positive and min_qty at most max_qty"));

    expect(
        config_error(
            std::string(head) +
            "[[instrument]]\nid = 1\nsymbol = \"A\"\n[[instrument]]\nid = 1\nsymbol = \"B\"\n"),
        std::string("6: instrument id 1 is used twice"));
    expect(config_error(std::string(head)), std::string("1: add at least one [[instrument]]"));
    expect(
        config_error("[[instrument]]\nid = 1\nsymbol = \"A\"\n"),
        std::string("1: missing [venue] table"));
    expect(
        config_error(std::string(head) + "[[instrument]]\nsymbol = \"A\"\n"),
        std::string("3: instrument needs an id"));

    expect(config_error("[venue\nname = \"x\"\n").starts_with("1: "), true);
    std::println("venue tests passed");
}
