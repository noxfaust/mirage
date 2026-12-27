#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace mirage
{

// prices are integers in the instrument's own price units; tick_size uses the same units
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
    OPEN,
    HALTED,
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
};

// venue rules for one tradable instrument
struct Instrument
{
    InstrumentId id = 0;
    std::string symbol{};
    Price tick_size = 1;
    Qty lot_size = 1;
    Qty min_qty = 1;
    Qty max_qty = 1'000'000;
    // limit prices further than this from the reference price are rejected; 0 disables the band
    Price price_band = 0;
    // seeds the band before the first trade; every trade moves it
    std::optional<Price> reference_price{};
    bool allow_market = true;
    SelfTradePrevention stp = SelfTradePrevention::CANCEL_RESTING;
};

}  // namespace mirage
