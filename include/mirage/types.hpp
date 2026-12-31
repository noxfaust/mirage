#pragma once

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace mirage
{

// prices are integers in the instrument's own price units; tick tables use the same units
using Price = std::int64_t;
using Qty = std::int64_t;
using Ns = std::int64_t;
using OrderId = std::uint64_t;
using TradeId = std::uint64_t;
using ClientOrderId = std::uint64_t;
using TraderId = std::uint32_t;
using InstrumentId = std::uint32_t;

enum class Side
{
    BUY,
    SELL,
};

enum class OrderType
{
    LIMIT,
    MARKET,
};

enum class TimeInForce
{
    DAY,
    IOC,
    FOK,
};

enum class SelfTradePrevention
{
    NONE,
    CANCEL_RESTING,
    CANCEL_AGGRESSOR,
};

enum class TradingStatus
{
    // new orders rejected, cancels allowed
    CLOSED,
    // orders collected without matching; leaving it uncrosses the book at one price
    AUCTION,
    CONTINUOUS,
    // like CLOSED, but the day is not over: resting orders stay
    HALTED,
};

// what happens when an order would trade, or is priced, outside a price limit
enum class LimitAction
{
    REJECT,
    HALT,
    AUCTION,
};

enum class RejectReason
{
    NONE,
    UNKNOWN_INSTRUMENT,
    UNKNOWN_ORDER,
    MARKET_CLOSED,
    BAD_PRICE_TICK,
    BAD_QTY_LOT,
    QTY_OUT_OF_RANGE,
    PRICE_OUT_OF_BAND,
    ORDER_TYPE_NOT_ALLOWED,
    POST_ONLY_WOULD_CROSS,
    // forced by the backdoor
    INJECTED,
    RATE_LIMIT,
};

enum class CancelReason
{
    NONE,
    REQUESTED,
    // IOC, FOK or market remainder that could not rest
    UNFILLED,
    SELF_TRADE,
    // the exchange pulled it, e.g. the backdoor cleared the book
    EXCHANGE,
    // day orders are cancelled when trading closes
    EXPIRED,
};

// from `from` upwards the tick is `tick`; bands sorted by `from`
struct TickBand
{
    Price from = 0;
    Price tick = 1;
};

// allowed distance from a centre price, in basis points; 0 turns it off
struct PriceLimit
{
    std::int64_t bps = 0;
    LimitAction action = LimitAction::REJECT;
    // for HALT and AUCTION: how long until trading continues; 0 stays until told otherwise
    Ns duration = 0;
};

struct PhaseChange
{
    Ns at = 0;
    TradingStatus status = TradingStatus::CONTINUOUS;
};

struct Instrument
{
    InstrumentId id = 0;
    std::string symbol{};
    // how protocols turn integer prices into decimals: 12505 with 2 decimals is 125.05
    int price_decimals = 0;
    std::vector<TickBand> tick_table{{.from = 0, .tick = 1}};
    Qty lot_size = 1;
    Qty min_qty = 1;
    Qty max_qty = 1'000'000;
    // prices outside are refused, e.g. ones the instrument's feed can't carry
    Price min_price = std::numeric_limits<Price>::min();
    Price max_price = std::numeric_limits<Price>::max();
    // e.g. yesterday's close; auctions replace it with their price
    std::optional<Price> reference_price{};
    // around the reference price, like NSE price bands or Euronext static collars
    PriceLimit static_limit{};
    // around the last trade price, like Euronext dynamic collars
    PriceLimit dynamic_limit{};
    bool allow_market = true;
    SelfTradePrevention stp = SelfTradePrevention::CANCEL_RESTING;
    TradingStatus initial_status = TradingStatus::CONTINUOUS;
    // phase changes over the day, in the caller's clock
    std::vector<PhaseChange> schedule{};
};

}  // namespace mirage
