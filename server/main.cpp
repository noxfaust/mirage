#include <chrono>
#include <csignal>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <print>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "mirage/exchange.hpp"
#include "mirage/feed_output.hpp"
#include "mirage/fix/gateway.hpp"
#include "mirage/itch/encoder.hpp"
#include "mirage/mapping.hpp"
#include "mirage/moldudp64/publisher.hpp"
#include "mirage/net/tcp_server.hpp"
#include "mirage/net/udp_sender.hpp"
#include "mirage/net/udp_server.hpp"
#include "mirage/ouch/gateway.hpp"
#include "mirage/router.hpp"
#include "mirage/venue.hpp"

using namespace mirage;

namespace
{

volatile std::sig_atomic_t g_stop = 0;

void request_stop(int)
{
    g_stop = 1;
}

auto read_file(const std::filesystem::path& path) -> std::expected<std::string, std::string>
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        return std::unexpected(std::format("cannot open {}", path.string()));
    }
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

auto line_at(std::string_view text, std::size_t line) -> std::string_view
{
    for (std::size_t i = 1; i < line && !text.empty(); ++i)
    {
        auto end = text.find('\n');
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    }
    return text.substr(0, text.find('\n'));
}

// compiler style: where, what, then the line itself with a caret under the column
void report(const ConfigError& error, std::string_view text, const std::string& name)
{
    if (error.line == 0)
    {
        std::println(stderr, "{}: error: {}", name, error.message);
        return;
    }
    std::println(stderr, "{}:{}:{}: error: {}", name, error.line, error.column, error.message);
    auto number = std::to_string(error.line);
    std::println(stderr, " {} | {}", number, line_at(text, error.line));
    std::println(
        stderr, " {} | {}^", std::string(number.size(), ' '),
        std::string(error.column > 0 ? error.column - 1 : 0, ' '));
}

auto now_ns() -> Ns
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// today's midnight in `timezone`, as nanoseconds since the epoch
auto midnight_in(const std::string& timezone) -> std::expected<Ns, std::string>
{
    using namespace std::chrono;
    const time_zone* zone = nullptr;
    // the standard library reports an unknown zone only by throwing
    try
    {
        zone = locate_zone(timezone);
    }
    catch (const std::runtime_error&)
    {
        return std::unexpected(std::format("unknown timezone \"{}\"", timezone));
    }
    auto today = floor<days>(zoned_time{zone, system_clock::now()}.get_local_time());
    auto midnight = zone->to_sys(today, choose::earliest);
    return duration_cast<nanoseconds>(midnight.time_since_epoch()).count();
}

auto status_name(TradingStatus status) -> std::string_view
{
    switch (status)
    {
        case TradingStatus::CLOSED:
            return "closed";
        case TradingStatus::AUCTION:
            return "auction";
        case TradingStatus::CONTINUOUS:
            return "continuous";
        case TradingStatus::HALTED:
            return "halted";
    }
    return "?";
}

// `parse` is parse_venue or parse_mapping
template <typename Config, typename Parse>
auto load(const std::filesystem::path& path, Parse parse) -> std::expected<Config, int>
{
    auto text = read_file(path);
    if (!text)
    {
        std::println(stderr, "mirage: {}", text.error());
        return std::unexpected(1);
    }
    auto config = parse(*text, path.string());
    if (!config)
    {
        report(config.error(), *text, path.string());
        return std::unexpected(1);
    }
    return std::move(*config);
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        std::println(stderr, "usage: mirage <venue pack directory or venue.toml>");
        return 2;
    }
    std::filesystem::path path = argv[1];
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec))
    {
        path /= "venue.toml";
    }
    auto venue = load<Venue>(path, parse_venue);
    if (!venue)
    {
        return venue.error();
    }
    // mapping.toml is optional: without it every protocol uses its standard codes
    Mapping mapping;
    if (auto mapping_path = path.parent_path() / "mapping.toml";
        std::filesystem::exists(mapping_path, ec))
    {
        auto loaded = load<Mapping>(mapping_path, parse_mapping);
        if (!loaded)
        {
            return loaded.error();
        }
        mapping = std::move(*loaded);
    }
    auto midnight = midnight_in(venue->timezone);
    if (!midnight)
    {
        std::println(stderr, "mirage: {}", midnight.error());
        return 1;
    }

    auto instruments = instruments_for_day(*venue, *midnight);
    if (venue->feed)
    {
        if (auto problem = itch::check(instruments))
        {
            std::println(stderr, "mirage: {}", *problem);
            return 1;
        }
        // the engine refuses what the feed can't carry, so the feed never sends a wrong price
        itch::fit_prices(instruments);
    }
    Exchange exchange{.engine = Engine(instruments), .feed = Feed(venue->seed)};
    auto fix_settings = venue->fix.value_or(FixSettings{});
    fix::Gateway fix_gateway(
        exchange, instruments,
        {.comp_id = fix_settings.comp_id, .codes = merged(fix::standard_codes(), mapping.fix)});
    auto ouch_settings = venue->ouch.value_or(OuchSettings{});
    ouch::Gateway ouch_gateway(
        exchange, instruments,
        {
            .session = ouch_settings.session,
            .midnight = *midnight,
            .codes = merged(ouch::standard_codes(), mapping.ouch),
        });
    Router router(exchange, fix_gateway, ouch_gateway);
    auto listen = [](bool wanted, const std::string& host,
                     int port) -> std::expected<std::optional<net::TcpServer>, int>
    {
        if (!wanted)
        {
            return std::nullopt;
        }
        auto opened = net::TcpServer::open(host, port);
        if (!opened)
        {
            std::println(stderr, "mirage: {}", opened.error());
            return std::unexpected(1);
        }
        return std::move(*opened);
    };
    auto fix_server = listen(venue->fix.has_value(), fix_settings.host, fix_settings.port);
    auto ouch_server = listen(venue->ouch.has_value(), ouch_settings.host, ouch_settings.port);
    if (!fix_server || !ouch_server)
    {
        return 1;
    }
    // shortcut: ITCH over MoldUDP64 is the only codec and framing, so the parser's choice needs no
    // switch yet
    struct LiveFeed
    {
        net::UdpSender sender;
        net::UdpServer resends;
        FeedOutput<itch::Encoder, moldudp64::Publisher> output;
    };
    std::optional<LiveFeed> feed;
    if (venue->feed)
    {
        const auto& settings = *venue->feed;
        auto sender = net::UdpSender::open(settings.host, settings.port);
        auto resends = sender ? net::UdpServer::open(settings.resend_host, settings.resend_port)
                              : std::unexpected(sender.error());
        if (!resends)
        {
            std::println(stderr, "mirage: {}", resends.error());
            return 1;
        }
        feed.emplace(
            std::move(*sender), std::move(*resends),
            FeedOutput(
                itch::Encoder(instruments, *midnight), moldudp64::Publisher(settings.session),
                venue->seed));
    }
    auto broadcast = [&](const std::vector<std::string>& datagrams)
    {
        for (const auto& datagram : datagrams)
        {
            feed->sender.send(datagram);
        }
    };
    auto publish = [&](const std::vector<Packet>& packets, Ns now)
    {
        if (feed)
        {
            broadcast(feed->output.publish(packets, now));
        }
    };
    if (feed)
    {
        broadcast(feed->output.start(now_ns()));
    }
    std::println("mirage: venue {} with {} instruments", venue->name, venue->instruments.size());
    // catch up on today's schedule before reporting where each instrument stands
    {
        auto now = now_ns();
        publish(router.advance(now), now);
    }
    std::map<InstrumentId, std::pair<std::string, TradingStatus>> shown;
    for (const auto& instrument : venue->instruments)
    {
        auto status = exchange.engine.status(instrument.id).value_or(instrument.initial_status);
        shown[instrument.id] = {instrument.symbol, status};
        std::println("{} {}", instrument.symbol, status_name(status));
    }
    if (*fix_server)
    {
        std::println(
            "fix: listening on {}:{} as {}", fix_settings.host, (*fix_server)->port(),
            fix_settings.comp_id);
    }
    if (*ouch_server)
    {
        std::println(
            "ouch: listening on {}:{} as session {}", ouch_settings.host, (*ouch_server)->port(),
            ouch_settings.session);
    }
    if (feed)
    {
        const auto& settings = *venue->feed;
        std::println(
            "feed: sending to {}:{}, resends on {}:{}", settings.host, settings.port,
            settings.resend_host, feed->resends.port());
    }
    // the port line is how scripts and tests find a port picked by the system
    std::fflush(stdout);

    std::signal(SIGINT, request_stop);
    std::signal(SIGTERM, request_stop);
    auto send = [&](std::optional<net::TcpServer>& server, Actions actions, Ns now)
    {
        publish(router.route(actions, now), now);
        if (server)
        {
            server->apply(actions.sends, actions.closes);
        }
    };
    auto serve =
        [&](std::optional<net::TcpServer>& server, auto& gateway, std::chrono::milliseconds wait)
    {
        auto polled = server->poll(wait);
        auto now = now_ns();
        for (auto& received : polled.received)
        {
            // the gateway may have closed it over an earlier message in this batch
            if (server->is_open(received.connection))
            {
                send(server, gateway.on_bytes(received.connection, received.bytes, now), now);
            }
        }
        for (auto id : polled.disconnected)
        {
            gateway.on_disconnect(id);
        }
    };
    // one thread: timers at least every millisecond, network traffic as soon as it arrives
    while (!g_stop)
    {
        auto now = now_ns();
        publish(router.advance(now), now);
        send(*fix_server, fix_gateway.on_timer(now), now);
        send(*ouch_server, ouch_gateway.on_timer(now), now);
        // shortcut: one poll per server, so OUCH traffic can wait up to 1 ms behind an idle FIX
        // poll; put both in one poll set if that matters
        auto wait = std::chrono::milliseconds(1);
        if (*fix_server)
        {
            serve(*fix_server, fix_gateway, std::exchange(wait, {}));
        }
        if (*ouch_server)
        {
            serve(*ouch_server, ouch_gateway, std::exchange(wait, {}));
        }
        if (feed)
        {
            broadcast(feed->output.on_timer(now));
            for (const auto& request : feed->resends.receive())
            {
                if (auto reply = feed->output.answer(request.bytes))
                {
                    feed->resends.reply(request.from, *reply);
                }
            }
        }
        if (wait.count() > 0)
        {
            std::this_thread::sleep_for(wait);
        }
        for (auto& [id, entry] : shown)
        {
            auto& [symbol, status] = entry;
            auto current = exchange.engine.status(id).value_or(status);
            if (current != status)
            {
                std::println("{} {} -> {}", symbol, status_name(status), status_name(current));
                status = current;
                std::fflush(stdout);
            }
        }
    }
    if (feed)
    {
        feed->sender.send(feed->output.end_of_session());
    }
    std::println("mirage: stopped");
}
