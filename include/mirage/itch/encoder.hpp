#pragma once

#include <flat_map>
#include <optional>
#include <string>
#include <vector>

#include "mirage/feed.hpp"
#include "mirage/fixed_layout.hpp"
#include "mirage/types.hpp"

namespace mirage::itch
{

// nullopt if every instrument fits ITCH; otherwise names the first that doesn't and why
auto check(const std::vector<Instrument>& instruments) -> std::optional<std::string>;

// narrows each instrument's price range to what ITCH carries: positive and 32 bits at 4 decimals;
// instruments must pass `check`
void fit_prices(std::vector<Instrument>& instruments);

// turns numbered engine packets into ITCH 5.0 message bodies; instruments must pass `check`
class Encoder
{
public:
    Encoder(const std::vector<Instrument>& instruments, Ns midnight);

    // System Event O, then per instrument a Stock Directory and a Stock Trading Action
    auto start() const -> std::vector<std::string>;
    auto encode(const Packet& packet) -> std::vector<std::string>;

private:
    struct Listing
    {
        Alpha<8> stock{};
        int decimals = 0;
        Qty lot_size = 1;
        TradingStatus initial_status = TradingStatus::CLOSED;
    };

    struct LiveOrder
    {
        Price price = 0;
        Qty qty = 0;
    };

    Ns m_midnight;
    std::flat_map<InstrumentId, Listing> m_listings;
    // order ids only grow, so new orders land at the end
    std::flat_map<OrderId, LiveOrder> m_orders;
};

}  // namespace mirage::itch
