#include "mirage/venue.hpp"

#include <algorithm>
#include <format>
#include <initializer_list>
#include <limits>
#include <optional>
#include <set>
#include <toml++/toml.hpp>
#include <utility>

namespace mirage
{

namespace
{

template <typename E>
struct Name
{
    std::string_view text;
    E value;
};

constexpr Name<TradingStatus> status_names[] = {
    {"closed", TradingStatus::CLOSED},
    {"auction", TradingStatus::AUCTION},
    {"continuous", TradingStatus::CONTINUOUS},
    {"halted", TradingStatus::HALTED},
};

constexpr Name<LimitAction> action_names[] = {
    {"reject", LimitAction::REJECT},
    {"halt", LimitAction::HALT},
    {"auction", LimitAction::AUCTION},
};

constexpr Name<SelfTradePrevention> stp_names[] = {
    {"none", SelfTradePrevention::NONE},
    {"cancel_resting", SelfTradePrevention::CANCEL_RESTING},
    {"cancel_aggressor", SelfTradePrevention::CANCEL_AGGRESSOR},
};

// keys an [[instrument]] may set; all but id and symbol may also go in [defaults]
constexpr std::string_view shared_keys[] = {
    "price_decimals",  "tick_table",   "lot_size",      "min_qty",      "max_qty",
    "reference_price", "static_limit", "dynamic_limit", "allow_market", "stp",
    "initial_status",  "schedule",
};

constexpr Ns ns_per_second = 1'000'000'000;

// keeps the first error only: later ones are usually knock-on effects of it
struct Reader
{
    std::optional<ConfigError> error{};

    void fail(const toml::node& node, std::string message)
    {
        if (error)
        {
            return;
        }
        error = ConfigError{
            .message = std::move(message),
            .line = node.source().begin.line,
            .column = node.source().begin.column,
        };
    }
};

template <typename T>
constexpr auto type_name() -> std::string_view
{
    if constexpr (std::is_same_v<T, std::string>)
    {
        return "a string";
    }
    else if constexpr (std::is_same_v<T, bool>)
    {
        return "true or false";
    }
    else if constexpr (std::is_same_v<T, toml::time>)
    {
        return "a time of day like 09:00:00";
    }
    else
    {
        return "an integer";
    }
}

template <typename T>
auto read(Reader& reader, const toml::node& node, std::string_view key) -> std::optional<T>
{
    auto value = node.value_exact<T>();
    if (!value)
    {
        reader.fail(node, std::format("{} must be {}", key, type_name<T>()));
    }
    return value;
}

template <typename E, std::size_t N>
auto read_enum(
    Reader& reader, const toml::node& node, std::string_view key, const Name<E> (&names)[N])
    -> std::optional<E>
{
    auto text = read<std::string>(reader, node, key);
    if (!text)
    {
        return std::nullopt;
    }
    for (const auto& name : names)
    {
        if (name.text == *text)
        {
            return name.value;
        }
    }
    std::string choices;
    for (const auto& name : names)
    {
        choices += std::format("{}\"{}\"", choices.empty() ? "" : ", ", name.text);
    }
    reader.fail(node, std::format("unknown {} \"{}\"; use one of {}", key, *text, choices));
    return std::nullopt;
}

auto read_table(Reader& reader, const toml::node& node, std::string_view key) -> const toml::table*
{
    auto table = node.as_table();
    if (!table)
    {
        reader.fail(node, std::format("{} must be a table", key));
    }
    return table;
}

auto read_array(Reader& reader, const toml::node& node, std::string_view key) -> const toml::array*
{
    auto array = node.as_array();
    if (!array)
    {
        reader.fail(node, std::format("{} must be an array", key));
    }
    return array;
}

void check_keys(
    Reader& reader, const toml::table& table, std::initializer_list<std::string_view> allowed,
    std::string_view where)
{
    for (const auto& [key, node] : table)
    {
        if (std::ranges::find(allowed, key.str()) == allowed.end())
        {
            reader.fail(node, std::format("unknown key \"{}\" in {}", key.str(), where));
        }
    }
}

void check_shared_keys(Reader& reader, const toml::table& table, bool allow_identity)
{
    for (const auto& [key, node] : table)
    {
        bool identity = key.str() == "id" || key.str() == "symbol";
        if ((identity && allow_identity) || std::ranges::contains(shared_keys, key.str()))
        {
            continue;
        }
        auto where = allow_identity ? "[[instrument]]" : "[defaults]";
        reader.fail(node, std::format("unknown key \"{}\" in {}", key.str(), where));
    }
}

auto read_limit(Reader& reader, const toml::node& node, std::string_view key) -> PriceLimit
{
    PriceLimit limit;
    auto table = read_table(reader, node, key);
    if (!table)
    {
        return limit;
    }
    check_keys(reader, *table, {"bps", "action", "duration"}, key);
    if (auto bps = table->get("bps"))
    {
        limit.bps = read<std::int64_t>(reader, *bps, "bps").value_or(0);
        if (limit.bps < 0)
        {
            reader.fail(*bps, "bps must not be negative");
        }
    }
    if (auto action = table->get("action"))
    {
        limit.action = read_enum(reader, *action, "action", action_names).value_or(limit.action);
    }
    if (auto duration = table->get("duration"))
    {
        auto seconds = read<std::int64_t>(reader, *duration, "duration (seconds)").value_or(0);
        if (seconds < 0)
        {
            reader.fail(*duration, "duration must not be negative");
        }
        limit.duration = seconds * ns_per_second;
    }
    return limit;
}

auto read_tick_table(Reader& reader, const toml::node& node) -> std::vector<TickBand>
{
    std::vector<TickBand> bands;
    auto array = read_array(reader, node, "tick_table");
    if (!array)
    {
        return bands;
    }
    for (const auto& item : *array)
    {
        auto table = read_table(reader, item, "a tick_table entry");
        if (!table)
        {
            return bands;
        }
        check_keys(reader, *table, {"from", "tick"}, "tick_table");
        TickBand band;
        if (auto from = table->get("from"))
        {
            band.from = read<std::int64_t>(reader, *from, "from").value_or(0);
        }
        if (auto tick = table->get("tick"))
        {
            band.tick = read<std::int64_t>(reader, *tick, "tick").value_or(1);
        }
        if (band.tick <= 0)
        {
            reader.fail(item, "tick must be positive");
        }
        if (!bands.empty() && band.from <= bands.back().from)
        {
            reader.fail(item, "tick_table must be sorted by from, lowest first");
        }
        bands.push_back(band);
    }
    if (bands.empty())
    {
        reader.fail(node, "tick_table needs at least one entry");
    }
    return bands;
}

auto read_schedule(Reader& reader, const toml::node& node) -> std::vector<PhaseChange>
{
    std::vector<PhaseChange> schedule;
    auto array = read_array(reader, node, "schedule");
    if (!array)
    {
        return schedule;
    }
    for (const auto& item : *array)
    {
        auto table = read_table(reader, item, "a schedule entry");
        if (!table)
        {
            return schedule;
        }
        check_keys(reader, *table, {"at", "status"}, "schedule");
        auto at = table->get("at");
        auto status = table->get("status");
        if (!at || !status)
        {
            reader.fail(item, "a schedule entry needs at and status");
            continue;
        }
        auto time = read<toml::time>(reader, *at, "at");
        auto phase = read_enum(reader, *status, "status", status_names);
        if (!time || !phase)
        {
            continue;
        }
        Ns seconds = time->hour * 3600 + time->minute * 60 + time->second;
        schedule.push_back({.at = seconds * ns_per_second + time->nanosecond, .status = *phase});
    }
    return schedule;
}

auto read_instrument(Reader& reader, const toml::table& own, const toml::table* defaults)
    -> Instrument
{
    check_shared_keys(reader, own, true);
    Instrument instrument;
    // the instrument's own value wins over [defaults]
    auto field = [&](std::string_view key) -> const toml::node*
    {
        if (auto node = own.get(key))
        {
            return node;
        }
        return defaults ? defaults->get(key) : nullptr;
    };
    auto integer = [&](std::string_view key) -> std::optional<std::int64_t>
    {
        auto node = field(key);
        return node ? read<std::int64_t>(reader, *node, key) : std::nullopt;
    };

    if (auto id = own.get("id"))
    {
        auto value = read<std::int64_t>(reader, *id, "id").value_or(0);
        if (value < 0 || value > std::numeric_limits<InstrumentId>::max())
        {
            reader.fail(*id, "id must fit in 32 bits and not be negative");
        }
        instrument.id = static_cast<InstrumentId>(value);
    }
    else
    {
        reader.fail(own, "instrument needs an id");
    }
    if (auto symbol = own.get("symbol"))
    {
        instrument.symbol = read<std::string>(reader, *symbol, "symbol").value_or("");
    }
    if (instrument.symbol.empty())
    {
        reader.fail(own, "instrument needs a symbol");
    }

    if (auto decimals = integer("price_decimals"))
    {
        if (*decimals < 0 || *decimals > 9)
        {
            reader.fail(*field("price_decimals"), "price_decimals must be between 0 and 9");
        }
        instrument.price_decimals = static_cast<int>(*decimals);
    }
    if (auto node = field("tick_table"))
    {
        instrument.tick_table = read_tick_table(reader, *node);
    }
    instrument.lot_size = integer("lot_size").value_or(instrument.lot_size);
    instrument.min_qty = integer("min_qty").value_or(instrument.min_qty);
    instrument.max_qty = integer("max_qty").value_or(instrument.max_qty);
    if (auto price = integer("reference_price"))
    {
        instrument.reference_price = *price;
    }
    if (auto node = field("static_limit"))
    {
        instrument.static_limit = read_limit(reader, *node, "static_limit");
    }
    if (auto node = field("dynamic_limit"))
    {
        instrument.dynamic_limit = read_limit(reader, *node, "dynamic_limit");
    }
    if (auto node = field("allow_market"))
    {
        instrument.allow_market =
            read<bool>(reader, *node, "allow_market").value_or(instrument.allow_market);
    }
    if (auto node = field("stp"))
    {
        instrument.stp = read_enum(reader, *node, "stp", stp_names).value_or(instrument.stp);
    }
    if (auto node = field("initial_status"))
    {
        instrument.initial_status = read_enum(reader, *node, "initial_status", status_names)
                                        .value_or(instrument.initial_status);
    }
    if (auto node = field("schedule"))
    {
        instrument.schedule = read_schedule(reader, *node);
    }

    if (instrument.lot_size <= 0 || instrument.min_qty <= 0 ||
        instrument.min_qty > instrument.max_qty)
    {
        reader.fail(own, "lot_size and min_qty must be positive and min_qty at most max_qty");
    }
    return instrument;
}

}  // namespace

auto parse_venue(std::string_view text, std::string_view source_name)
    -> std::expected<Venue, ConfigError>
{
    auto parsed = toml::parse(text, source_name);
    if (!parsed)
    {
        const auto& error = parsed.error();
        return std::unexpected(
            ConfigError{
                .message = std::string(error.description()),
                .line = error.source().begin.line,
                .column = error.source().begin.column,
            });
    }
    const toml::table& root = parsed.table();
    Reader reader;
    Venue venue;
    check_keys(reader, root, {"venue", "defaults", "instrument", "fix"}, "the file");

    if (auto node = root.get("venue"); !node)
    {
        reader.fail(root, "missing [venue] table");
    }
    else if (auto table = read_table(reader, *node, "venue"))
    {
        check_keys(reader, *table, {"name", "timezone", "seed"}, "[venue]");
        if (auto name = table->get("name"))
        {
            venue.name = read<std::string>(reader, *name, "name").value_or("");
        }
        if (venue.name.empty())
        {
            reader.fail(*table, "[venue] needs a name");
        }
        if (auto timezone = table->get("timezone"))
        {
            venue.timezone = read<std::string>(reader, *timezone, "timezone").value_or("UTC");
        }
        if (auto seed = table->get("seed"))
        {
            auto value = read<std::int64_t>(reader, *seed, "seed").value_or(1);
            if (value < 0)
            {
                reader.fail(*seed, "seed must not be negative");
            }
            venue.seed = static_cast<std::uint64_t>(value);
        }
    }

    if (auto node = root.get("fix"))
    {
        if (auto table = read_table(reader, *node, "fix"))
        {
            check_keys(reader, *table, {"comp_id", "host", "port"}, "[fix]");
            FixSettings fix;
            if (auto comp_id = table->get("comp_id"))
            {
                fix.comp_id = read<std::string>(reader, *comp_id, "comp_id").value_or(fix.comp_id);
            }
            if (auto host = table->get("host"))
            {
                fix.host = read<std::string>(reader, *host, "host").value_or(fix.host);
            }
            if (auto port = table->get("port"))
            {
                auto value = read<std::int64_t>(reader, *port, "port").value_or(fix.port);
                if (value < 0 || value > 65535)
                {
                    reader.fail(*port, "port must be between 0 and 65535");
                }
                fix.port = static_cast<int>(value);
            }
            venue.fix = fix;
        }
    }

    const toml::table* defaults = nullptr;
    if (auto node = root.get("defaults"))
    {
        defaults = read_table(reader, *node, "defaults");
        if (defaults)
        {
            check_shared_keys(reader, *defaults, false);
        }
    }

    std::set<InstrumentId> ids;
    auto instruments = root.get("instrument");
    auto array = instruments ? read_array(reader, *instruments, "instrument") : nullptr;
    if (!array || array->empty())
    {
        reader.fail(root, "add at least one [[instrument]]");
        return std::unexpected(std::move(*reader.error));
    }
    for (const auto& item : *array)
    {
        auto table = read_table(reader, item, "instrument");
        if (!table)
        {
            break;
        }
        auto instrument = read_instrument(reader, *table, defaults);
        if (!ids.insert(instrument.id).second)
        {
            reader.fail(item, std::format("instrument id {} is used twice", instrument.id));
        }
        venue.instruments.push_back(std::move(instrument));
    }

    if (reader.error)
    {
        return std::unexpected(std::move(*reader.error));
    }
    return venue;
}

auto instruments_for_day(const Venue& venue, Ns midnight) -> std::vector<Instrument>
{
    auto instruments = venue.instruments;
    for (auto& instrument : instruments)
    {
        for (auto& change : instrument.schedule)
        {
            change.at += midnight;
        }
    }
    return instruments;
}

}  // namespace mirage
