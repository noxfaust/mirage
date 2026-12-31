#include <algorithm>
#include <cstdint>
#include <format>
#include <print>
#include <string>
#include <vector>

#include "mirage/detail/overloaded.hpp"
#include "mirage/exchange.hpp"
#include "mirage/feed_output.hpp"
#include "mirage/itch/encoder.hpp"
#include "mirage/itch/message.hpp"
#include "mirage/moldudp64/publisher.hpp"
#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

namespace
{

// std distributions differ between standard libraries; this keeps a seed's run the same everywhere
struct Random
{
    std::uint64_t state = 1;

    auto next() -> std::uint64_t
    {
        std::uint64_t z = (state += 0x9e37'79b9'7f4a'7c15);
        z = (z ^ (z >> 30)) * 0xbf58'476d'1ce4'e5b9;
        z = (z ^ (z >> 27)) * 0x94d0'49bb'1331'11eb;
        return z ^ (z >> 31);
    }
    auto below(std::uint64_t n) -> std::uint64_t
    {
        return next() % n;
    }
    auto between(std::int64_t low, std::int64_t high) -> std::int64_t
    {
        return low + static_cast<std::int64_t>(below(static_cast<std::uint64_t>(high - low + 1)));
    }
    auto chance(int percent) -> bool
    {
        return below(100) < static_cast<std::uint64_t>(percent);
    }
};

auto describe(OrderId id, Side side, Price price, Qty qty) -> std::string
{
    return std::format("#{} {} {}@{}", id, side == Side::BUY ? "buy" : "sell", qty, price);
}

// one instrument's book as a feed client rebuilds it, using nothing but market data
struct FeedBook
{
    struct Order
    {
        OrderId id = 0;
        Side side = Side::BUY;
        Price price = 0;
        Qty qty = 0;
        // queue position: later arrivals rest behind earlier ones at the same price
        std::uint64_t arrival = 0;
    };

    InstrumentId instrument = 0;
    TradingStatus status = TradingStatus::CLOSED;
    std::vector<Order> orders{};
    std::uint64_t next_arrival = 0;

    auto find(OrderId id) -> std::vector<Order>::iterator
    {
        return std::ranges::find(orders, id, &Order::id);
    }

    void apply(const MdUpdate& update)
    {
        switch (update.type)
        {
            case MdType::ADD:
                expect(find(update.order_id) == orders.end(), true);
                orders.push_back({
                    .id = update.order_id,
                    .side = update.side,
                    .price = update.price,
                    .qty = update.qty,
                    .arrival = next_arrival++,
                });
                return;
            case MdType::MODIFY:
            {
                auto order = find(update.order_id);
                expect(order != orders.end(), true);
                // an update that keeps queue priority may only shrink the order
                expect(update.qty > 0 && update.qty <= order->qty, true);
                expect(update.price, order->price);
                order->qty = update.qty;
                return;
            }
            case MdType::DELETE:
            {
                auto order = find(update.order_id);
                expect(order != orders.end(), true);
                orders.erase(order);
                return;
            }
            case MdType::TRADE:
                // the passive side's MODIFY or DELETE follows; auction trades name no order
                expect(update.order_id == 0 || find(update.order_id) != orders.end(), true);
                return;
            case MdType::STATUS:
                status = update.status;
                return;
        }
    }

    void load(const Snapshot& snapshot)
    {
        status = snapshot.status;
        orders.clear();
        for (const auto& order : snapshot.orders)
        {
            orders.push_back({
                .id = order.id,
                .side = order.side,
                .price = order.price,
                .qty = order.leaves,
                .arrival = next_arrival++,
            });
        }
    }

    // bids best first, then asks best first; time priority within a price
    auto in_priority_order() const -> std::vector<std::string>
    {
        auto sorted = orders;
        std::ranges::sort(
            sorted,
            [](const Order& a, const Order& b)
            {
                if (a.side != b.side)
                {
                    return a.side == Side::BUY;
                }
                if (a.price != b.price)
                {
                    return a.side == Side::BUY ? a.price > b.price : a.price < b.price;
                }
                return a.arrival < b.arrival;
            });
        std::vector<std::string> result;
        for (const auto& o : sorted)
        {
            result.push_back(describe(o.id, o.side, o.price, o.qty));
        }
        return result;
    }
};

auto engine_book(const Exchange& exchange, InstrumentId instrument) -> std::vector<std::string>
{
    std::vector<std::string> result;
    for (const auto& o : exchange.engine.orders(instrument))
    {
        result.push_back(describe(o.id, o.side, o.price, o.leaves));
    }
    return result;
}

// covers every rule that emits market data: tick bands, lots, STP both ways, dynamic limits
// that halt or start an auction, and a schedule that opens with an auction and closes
auto instruments() -> std::vector<Instrument>
{
    return {
        {
            .id = 1,
            .symbol = "HALTS",
            .tick_table = {{.from = 0, .tick = 25}},
            .reference_price = 5000,
            .dynamic_limit = {.bps = 150, .action = LimitAction::HALT, .duration = 2'000},
            .stp = SelfTradePrevention::CANCEL_RESTING,
        },
        {
            .id = 2,
            .symbol = "AUCTIONS",
            .tick_table = {{.from = 0, .tick = 5}, {.from = 1000, .tick = 10}},
            .lot_size = 10,
            .reference_price = 1000,
            .dynamic_limit = {.bps = 300, .action = LimitAction::AUCTION, .duration = 3'000},
            .stp = SelfTradePrevention::CANCEL_AGGRESSOR,
        },
        {
            .id = 3,
            .symbol = "SCHEDULE",
            .reference_price = 200,
            .stp = SelfTradePrevention::NONE,
            .initial_status = TradingStatus::AUCTION,
            .schedule =
                {{.at = 30'000, .status = TradingStatus::CONTINUOUS},
                 {.at = 150'000, .status = TradingStatus::CLOSED}},
        },
    };
}

struct Market
{
    Price centre = 0;
    Price tick = 1;
    Qty lot = 1;
};

const std::vector<Market> markets = {
    {.centre = 5000, .tick = 25, .lot = 1},
    {.centre = 1000, .tick = 10, .lot = 10},
    {.centre = 200, .tick = 1, .lot = 1},
};

auto random_status(Random& random) -> TradingStatus
{
    constexpr TradingStatus all[] = {
        TradingStatus::CONTINUOUS, TradingStatus::CONTINUOUS, TradingStatus::AUCTION,
        TradingStatus::HALTED, TradingStatus::CLOSED};
    return all[random.below(std::size(all))];
}

auto random_new_order(Random& random, InstrumentId instrument) -> NewOrder
{
    const auto& market = markets[instrument - 1];
    bool off_tick = random.chance(3);
    bool odd_lot = random.chance(3);
    return {
        .trader = static_cast<TraderId>(random.between(1, 3)),
        .client_order_id = random.next(),
        .instrument = instrument,
        .side = random.chance(50) ? Side::BUY : Side::SELL,
        .type = random.chance(10) ? OrderType::MARKET : OrderType::LIMIT,
        .tif = random.chance(80)   ? TimeInForce::DAY
               : random.chance(50) ? TimeInForce::IOC
                                   : TimeInForce::FOK,
        .price = market.centre + market.tick * random.between(-8, 8) + (off_tick ? 1 : 0),
        .qty = market.lot * random.between(1, 20) + (odd_lot ? 1 : 0),
        .post_only = random.chance(10),
    };
}

// a request against a resting order, or now and then one the engine must refuse
auto random_amend(Random& random, const Exchange& exchange, InstrumentId instrument) -> Request
{
    auto resting = exchange.engine.orders(instrument);
    if (resting.empty() || random.chance(5))
    {
        return CancelOrder{.trader = 1, .client_order_id = random.next(), .order_id = 999'999};
    }
    const auto& order = resting[random.below(resting.size())];
    TraderId trader = random.chance(5) ? order.trader % 3 + 1 : order.trader;
    if (random.chance(50))
    {
        return CancelOrder{
            .trader = trader, .client_order_id = random.next(), .order_id = order.id};
    }
    const auto& market = markets[instrument - 1];
    bool same_price = random.chance(40);
    return ReplaceOrder{
        .trader = trader,
        .client_order_id = random.next(),
        .order_id = order.id,
        .price = same_price ? order.price : order.price + market.tick * random.between(-3, 3),
        .qty = order.cum + market.lot * random.between(1, 20),
    };
}

auto random_backdoor(Random& random, InstrumentId instrument) -> backdoor::Command
{
    switch (random.below(4))
    {
        case 0:
            return backdoor::SetStatus{.instrument = instrument, .status = random_status(random)};
        case 1:
            return backdoor::ClearBook{.instrument = instrument};
        case 2:
            return backdoor::RejectNext{.count = static_cast<int>(random.between(1, 3))};
        default:
            return backdoor::InjectOrder{.order = random_new_order(random, instrument)};
    }
}

auto random_feed_fault(Random& random) -> backdoor::Command
{
    switch (random.below(5))
    {
        case 0:
            return backdoor::SetFeedFaults{
                .faults = {.drop = 0.05, .duplicate = 0.05, .reorder = 0.05}};
        case 1:
            return backdoor::SetFeedFaults{};
        case 2:
            return backdoor::DropPackets{.count = static_cast<int>(random.between(1, 3))};
        case 3:
            return backdoor::PauseFeed{};
        default:
            return backdoor::ResumeFeed{};
    }
}

// every trade in the feed matches exactly one pair of fills: same id, price and quantity
void check_trades(const Delivery& delivery)
{
    std::vector<std::string> from_feed;
    for (const auto& packet : delivery.packets)
    {
        for (const auto& update : packet.updates)
        {
            if (update.type == MdType::TRADE)
            {
                from_feed.push_back(
                    std::format("{} {}@{}", update.trade_id, update.qty, update.price));
            }
        }
    }
    std::vector<std::string> from_fills;
    for (const auto& report : delivery.execs)
    {
        if (report.type == ExecType::TRADE)
        {
            from_fills.push_back(
                std::format("{} {}@{}", report.trade_id, report.last_qty, report.last_price));
        }
    }
    std::ranges::sort(from_fills);
    std::vector<std::string> pairs;
    for (std::size_t i = 0; i < from_fills.size(); i += 2)
    {
        expect(i + 1 < from_fills.size() && from_fills[i] == from_fills[i + 1], true);
        pairs.push_back(from_fills[i]);
    }
    std::ranges::sort(from_feed);
    expect(from_feed, pairs);
}

struct Run
{
    Exchange exchange;
    std::vector<FeedBook> books{};
    Random random{};
    Ns now = 0;

    explicit Run(std::uint64_t seed)
        : exchange{.engine = Engine(instruments()), .feed = Feed(seed)},
          random{.state = seed}
    {
        for (const auto& instrument : instruments())
        {
            auto& book = books.emplace_back(FeedBook{.instrument = instrument.id});
            book.load(snapshot(exchange, instrument.id));
        }
    }

    auto book(InstrumentId instrument) -> FeedBook&
    {
        return books[instrument - 1];
    }

    // one random thing a strategy, the clock or a test could do
    auto step(bool feed_faults) -> Delivery
    {
        now += random.between(0, 200);
        auto instrument = static_cast<InstrumentId>(random.between(1, 3));
        auto roll = random.below(100);
        if (roll < 55)
        {
            return submit(exchange, random_new_order(random, instrument), now);
        }
        if (roll < 85)
        {
            return submit(exchange, random_amend(random, exchange, instrument), now);
        }
        if (roll < 92)
        {
            return advance(exchange, now);
        }
        if (feed_faults && roll < 96)
        {
            return control(exchange, random_feed_fault(random), now);
        }
        return control(exchange, random_backdoor(random, instrument), now);
    }

    auto matches_engine() -> bool
    {
        for (auto& book : books)
        {
            expect(book.in_priority_order(), engine_book(exchange, book.instrument));
            expect(
                book.status,
                exchange.engine.status(book.instrument).value_or(TradingStatus::CLOSED));
        }
        return true;
    }
};

// a clean feed: after every step the books rebuilt from it equal the engine's, order by order
void clean_feed(std::uint64_t seed, int steps)
{
    Run run(seed);
    for (int i = 0; i < steps; ++i)
    {
        failure_context = std::format("clean feed, seed {}, step {}", seed, i);
        auto delivery = run.step(false);
        check_trades(delivery);
        for (const auto& packet : delivery.packets)
        {
            for (const auto& update : packet.updates)
            {
                run.book(update.instrument).apply(update);
            }
        }
        run.matches_engine();
    }
}

// one instrument's book as an ITCH client rebuilds it from the wire
struct ItchBook
{
    FeedBook book{};
    char state = 'H';

    void shrink(OrderId id, std::uint32_t shares)
    {
        auto order = book.find(id);
        expect(order != book.orders.end(), true);
        order->qty -= shares;
        if (order->qty == 0)
        {
            book.orders.erase(order);
        }
    }

    void apply(const itch::Message& message)
    {
        std::visit(
            detail::Overloaded{
                [&](const itch::AddOrder& m)
                {
                    book.orders.push_back({
                        .id = m.order_reference_number,
                        .side = m.side == 'B' ? Side::BUY : Side::SELL,
                        // the test instruments have no decimals, and ITCH has 4
                        .price = m.price / 10'000,
                        .qty = m.shares,
                        .arrival = book.next_arrival++,
                    });
                },
                [&](const itch::OrderExecuted& m)
                {
                    shrink(m.order_reference_number, m.executed_shares);
                },
                [&](const itch::OrderExecutedWithPrice& m)
                {
                    shrink(m.order_reference_number, m.executed_shares);
                },
                [&](const itch::OrderCancel& m)
                {
                    shrink(m.order_reference_number, m.cancelled_shares);
                },
                [&](const itch::OrderDelete& m)
                {
                    auto order = book.find(m.order_reference_number);
                    expect(order != book.orders.end(), true);
                    book.orders.erase(order);
                },
                [&](const itch::StockTradingAction& m)
                {
                    state = m.trading_state;
                },
                [](const auto&)
                {
                },
            },
            message);
    }
};

auto itch_state(TradingStatus status) -> char
{
    switch (status)
    {
        case TradingStatus::CONTINUOUS:
            return 'T';
        case TradingStatus::AUCTION:
            return 'Q';
        case TradingStatus::CLOSED:
        case TradingStatus::HALTED:
            return 'H';
    }
    return '?';
}

// the books an ITCH client rebuilds from MoldUDP64 datagrams equal the engine's, order by order
void itch_feed(std::uint64_t seed, int steps)
{
    Run run(seed);
    FeedOutput output(itch::Encoder(instruments(), 0), moldudp64::Publisher("FEED"));
    std::vector<ItchBook> books(instruments().size());
    auto receive = [&](const std::vector<std::string>& datagrams)
    {
        for (const auto& datagram : datagrams)
        {
            auto packet = moldudp64::decode(datagram);
            expect(packet.has_value(), true);
            for (const auto& bytes : packet->messages)
            {
                auto message = itch::decode(bytes);
                expect(message.has_value(), true);
                auto locate = std::visit(
                    [](const auto& m)
                    {
                        return m.header.stock_locate;
                    },
                    *message);
                if (locate != 0)
                {
                    books[locate - 1].apply(*message);
                }
            }
        }
    };
    receive(output.start(0));
    for (int i = 0; i < steps; ++i)
    {
        failure_context = std::format("itch feed, seed {}, step {}", seed, i);
        receive(output.publish(run.step(false).packets, run.now));
        for (InstrumentId id = 1; id <= books.size(); ++id)
        {
            expect(books[id - 1].book.in_priority_order(), engine_book(run.exchange, id));
            expect(
                books[id - 1].state,
                itch_state(run.exchange.engine.status(id).value_or(TradingStatus::CLOSED)));
        }
    }
}

// a damaged feed: a client that drops stale packets and recovers gaps from snapshots is right
// every time it believes it is up to date
void damaged_feed(std::uint64_t seed, int steps)
{
    Run run(seed);
    SeqNum applied = 0;
    int recoveries = 0;
    int in_sync = 0;
    for (int i = 0; i < steps; ++i)
    {
        failure_context = std::format("damaged feed, seed {}, step {}", seed, i);
        for (const auto& packet : run.step(true).packets)
        {
            if (packet.seq <= applied)
            {
                continue;
            }
            if (packet.seq > applied + 1)
            {
                for (auto& book : run.books)
                {
                    auto recovered = snapshot(run.exchange, book.instrument);
                    book.load(recovered);
                    applied = recovered.seq;
                }
                ++recoveries;
                continue;
            }
            for (const auto& update : packet.updates)
            {
                run.book(update.instrument).apply(update);
            }
            applied = packet.seq;
        }
        if (applied == run.exchange.feed.last_seq())
        {
            run.matches_engine();
            ++in_sync;
        }
    }
    // without these the test could pass by never checking anything
    failure_context = std::format("damaged feed, seed {}", seed);
    expect(recoveries > 0, true);
    expect(in_sync > steps / 4, true);
}

}  // namespace

int main()
{
    for (std::uint64_t seed = 1; seed <= 20; ++seed)
    {
        clean_feed(seed, 3'000);
        damaged_feed(seed, 3'000);
        itch_feed(seed, 2'000);
    }
    std::println("market data tests passed");
}
