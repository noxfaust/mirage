#include "mirage/itch/encoder.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <limits>

#include "mirage/itch/message.hpp"

namespace mirage::itch
{

namespace
{

constexpr int itch_decimals = 4;

auto trading_state(TradingStatus status) -> char
{
    switch (status)
    {
        case TradingStatus::CONTINUOUS:
            return 'T';
        case TradingStatus::AUCTION:
            return 'Q';
        // ITCH has no closed state
        case TradingStatus::CLOSED:
        case TradingStatus::HALTED:
            return 'H';
    }
    return 'H';
}

auto scale(int decimals) -> Price
{
    Price result = 1;
    for (int i = decimals; i < itch_decimals; ++i)
    {
        result *= 10;
    }
    return result;
}

}  // namespace

auto check(const std::vector<Instrument>& instruments) -> std::optional<std::string>
{
    for (const auto& instrument : instruments)
    {
        auto id = instrument.id;
        if (id > std::numeric_limits<std::uint16_t>::max())
        {
            return std::format("instrument {}: id must be at most 65535", id);
        }
        if (instrument.symbol.size() > 8)
        {
            return std::format(
                "instrument {}: symbol \"{}\" is longer than 8 characters", id, instrument.symbol);
        }
        if (instrument.price_decimals > itch_decimals)
        {
            return std::format(
                "instrument {}: ITCH prices have 4 decimals, not {}", id,
                instrument.price_decimals);
        }
        if (instrument.max_qty > std::numeric_limits<std::uint32_t>::max())
        {
            return std::format("instrument {}: max_qty must fit 32 bits", id);
        }
    }
    return std::nullopt;
}

void fit_prices(std::vector<Instrument>& instruments)
{
    for (auto& instrument : instruments)
    {
        Price highest =
            std::numeric_limits<std::uint32_t>::max() / scale(instrument.price_decimals);
        instrument.min_price = std::max(instrument.min_price, Price{1});
        instrument.max_price = std::min(instrument.max_price, highest);
    }
}

Encoder::Encoder(const std::vector<Instrument>& instruments, Ns midnight)
    : m_midnight(midnight)
{
    for (const auto& instrument : instruments)
    {
        m_listings[instrument.id] = {
            .stock = alpha<8>(instrument.symbol),
            .decimals = instrument.price_decimals,
            .lot_size = instrument.lot_size,
            .initial_status = instrument.initial_status,
        };
    }
}

auto Encoder::start() const -> std::vector<std::string>
{
    std::vector<std::string> out{mirage::encode(SystemEvent{.event_code = 'O'})};
    for (const auto& [id, listing] : m_listings)
    {
        Header header{.stock_locate = static_cast<std::uint16_t>(id)};
        out.push_back(
            mirage::encode(
                StockDirectory{
                    .header = header,
                    .stock = listing.stock,
                    .round_lot_size = static_cast<std::uint32_t>(listing.lot_size),
                }));
        out.push_back(
            mirage::encode(
                StockTradingAction{
                    .header = header,
                    .stock = listing.stock,
                    .trading_state = trading_state(listing.initial_status),
                }));
    }
    return out;
}

auto Encoder::encode(const Packet& packet) -> std::vector<std::string>
{
    using mirage::encode;
    std::vector<std::string> out;
    // an execution already shrinks or removes the order, so its MODIFY or DELETE is not sent
    std::optional<OrderId> executed;
    for (const auto& update : packet.updates)
    {
        const auto& listing = m_listings.at(update.instrument);
        Header header{
            .stock_locate = static_cast<std::uint16_t>(update.instrument),
            .timestamp = {static_cast<std::uint64_t>(update.time - m_midnight)},
        };
        // fit_prices keeps engine prices in range, so this never truncates
        auto price = [&](Price engine_price)
        {
            return static_cast<std::uint32_t>(engine_price * scale(listing.decimals));
        };
        auto shares = static_cast<std::uint32_t>(update.qty);
        bool swallowed = executed == update.order_id;
        if (update.type == MdType::MODIFY || update.type == MdType::DELETE)
        {
            executed.reset();
        }
        switch (update.type)
        {
            case MdType::ADD:
                m_orders[update.order_id] = {.price = update.price, .qty = update.qty};
                out.push_back(encode(
                    AddOrder{
                        .header = header,
                        .order_reference_number = update.order_id,
                        .side = update.side == Side::BUY ? 'B' : 'S',
                        .shares = shares,
                        .stock = listing.stock,
                        .price = price(update.price),
                    }));
                break;
            case MdType::TRADE:
                if (update.order_id == 0)
                {
                    // shortcut: auction fills reach ITCH clients as cancels and deletes plus one
                    // Cross Trade; report each fill as an execution once the engine names the
                    // orders
                    out.push_back(encode(
                        CrossTrade{
                            .header = header,
                            .shares = static_cast<std::uint64_t>(update.qty),
                            .stock = listing.stock,
                            .cross_price = price(update.price),
                            .match_number = update.trade_id,
                        }));
                    break;
                }
                executed = update.order_id;
                if (m_orders.at(update.order_id).price == update.price)
                {
                    out.push_back(encode(
                        OrderExecuted{
                            .header = header,
                            .order_reference_number = update.order_id,
                            .executed_shares = shares,
                            .match_number = update.trade_id,
                        }));
                }
                else
                {
                    out.push_back(encode(
                        OrderExecutedWithPrice{
                            .header = header,
                            .order_reference_number = update.order_id,
                            .executed_shares = shares,
                            .match_number = update.trade_id,
                            .execution_price = price(update.price),
                        }));
                }
                break;
            case MdType::MODIFY:
            {
                auto& order = m_orders.at(update.order_id);
                if (!swallowed)
                {
                    out.push_back(encode(
                        OrderCancel{
                            .header = header,
                            .order_reference_number = update.order_id,
                            .cancelled_shares = static_cast<std::uint32_t>(order.qty - update.qty),
                        }));
                }
                order.qty = update.qty;
                break;
            }
            case MdType::DELETE:
                m_orders.erase(update.order_id);
                if (!swallowed)
                {
                    out.push_back(encode(
                        OrderDelete{.header = header, .order_reference_number = update.order_id}));
                }
                break;
            case MdType::STATUS:
                out.push_back(encode(
                    StockTradingAction{
                        .header = header,
                        .stock = listing.stock,
                        .trading_state = trading_state(update.status),
                    }));
                break;
        }
    }
    return out;
}

}  // namespace mirage::itch
