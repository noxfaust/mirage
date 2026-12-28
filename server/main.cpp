#include <chrono>
#include <csignal>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <ouch/ouch.hpp>
#include <print>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "fix_listener.hpp"
#include "mirage/exchange.hpp"
#include "mirage/fix/gateway.hpp"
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

// byte offset of a 1 based line and column, for ouch
auto offset_of(std::string_view text, std::size_t line, std::size_t column) -> std::size_t
{
    std::size_t offset = 0;
    for (std::size_t i = 1; i < line && offset < text.size(); ++i)
    {
        offset = text.find('\n', offset);
        offset = offset == std::string_view::npos ? text.size() : offset + 1;
    }
    return std::min(offset + (column > 0 ? column - 1 : 0), text.size());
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

auto load(const std::filesystem::path& path) -> std::expected<Venue, int>
{
    auto text = read_file(path);
    if (!text)
    {
        std::println(stderr, "mirage: {}", text.error());
        return std::unexpected(1);
    }
    auto venue = parse_venue(*text, path.string());
    if (!venue)
    {
        const auto& error = venue.error();
        ouch::Diagnostic diagnostic{.message = error.message};
        if (error.line > 0)
        {
            diagnostic.labels = {{.offset = offset_of(*text, error.line, error.column)}};
        }
        ouch::report(diagnostic, {.name = path.string(), .text = *text});
        return std::unexpected(1);
    }
    return std::move(*venue);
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
    auto venue = load(path);
    if (!venue)
    {
        return venue.error();
    }
    auto midnight = midnight_in(venue->timezone);
    if (!midnight)
    {
        std::println(stderr, "mirage: {}", midnight.error());
        return 1;
    }

    auto instruments = instruments_for_day(*venue, *midnight);
    Exchange exchange{.engine = Engine(instruments), .feed = Feed(venue->seed)};
    auto fix_settings = venue->fix.value_or(FixSettings{});
    fix::Gateway gateway(exchange, instruments, {.comp_id = fix_settings.comp_id});
    std::optional<server::FixListener> listener;
    if (venue->fix)
    {
        auto opened = server::FixListener::open(fix_settings.host, fix_settings.port);
        if (!opened)
        {
            std::println(stderr, "mirage: {}", opened.error());
            return 1;
        }
        listener.emplace(std::move(*opened));
    }
    std::println("mirage: venue {} with {} instruments", venue->name, venue->instruments.size());
    // catch up on today's schedule before reporting where each instrument stands
    gateway.on_timer(now_ns());
    std::map<InstrumentId, std::pair<std::string, TradingStatus>> shown;
    for (const auto& instrument : venue->instruments)
    {
        auto status = exchange.engine.status(instrument.id).value_or(instrument.initial_status);
        shown[instrument.id] = {instrument.symbol, status};
        std::println("{} {}", instrument.symbol, status_name(status));
    }
    if (listener)
    {
        std::println(
            "fix: listening on {}:{} as {}", fix_settings.host, listener->port(),
            fix_settings.comp_id);
    }
    // the port line is how scripts and tests find a port picked by the system
    std::fflush(stdout);

    std::signal(SIGINT, request_stop);
    std::signal(SIGTERM, request_stop);
    // one thread: timers at least every millisecond, network traffic as soon as it arrives
    while (!g_stop)
    {
        auto actions = gateway.on_timer(now_ns());
        if (listener)
        {
            listener->apply(actions);
            listener->poll(gateway, now_ns(), std::chrono::milliseconds(1));
        }
        else
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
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
    std::println("mirage: stopped");
}
