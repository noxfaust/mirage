#include "mirage/ouch/gateway.hpp"

#include <algorithm>
#include <string>
#include <utility>

#include "mirage/detail/overloaded.hpp"

namespace mirage::ouch
{

namespace
{

constexpr int ouch_decimals = 4;

auto power_of_ten(int exponent) -> Price
{
    Price result = 1;
    for (int i = 0; i < exponent; ++i)
    {
        result *= 10;
    }
    return result;
}

// nullopt when the price is finer than the instrument's decimals allow
auto to_engine_price(std::uint32_t price, int decimals) -> std::optional<Price>
{
    if (decimals >= ouch_decimals)
    {
        return Price{price} * power_of_ten(decimals - ouch_decimals);
    }
    auto scale = power_of_ten(ouch_decimals - decimals);
    if (price % scale != 0)
    {
        return std::nullopt;
    }
    return Price{price} / scale;
}

auto to_ouch_price(Price price, int decimals) -> std::uint32_t
{
    if (decimals >= ouch_decimals)
    {
        return static_cast<std::uint32_t>(price / power_of_ten(decimals - ouch_decimals));
    }
    return static_cast<std::uint32_t>(price * power_of_ten(ouch_decimals - decimals));
}

template <std::size_t N>
auto text(const Alpha<N>& field) -> std::string
{
    return std::string(trimmed(field));
}

}  // namespace

auto standard_codes() -> Codes
{
    return {
        .side =
            {.codes = {{"B", Side::BUY}, {"S", Side::SELL}, {"T", Side::SELL}, {"E", Side::SELL}}},
        .time_in_force =
            {.codes =
                 {{"99998", TimeInForce::DAY},
                  {"99999", TimeInForce::DAY},
                  {"0", TimeInForce::IOC}}},
        .reject_reason =
            {.codes =
                 {{"S", RejectReason::UNKNOWN_INSTRUMENT},
                  {"C", RejectReason::MARKET_CLOSED},
                  {"X", RejectReason::BAD_PRICE_TICK},
                  {"X", RejectReason::PRICE_OUT_OF_BAND},
                  {"Z", RejectReason::BAD_QTY_LOT},
                  {"Z", RejectReason::QTY_OUT_OF_RANGE}}},
        .cancel_reason =
            {.codes =
                 {{"I", CancelReason::UNFILLED},
                  {"Q", CancelReason::SELF_TRADE},
                  {"S", CancelReason::EXCHANGE},
                  {"E", CancelReason::EXPIRED}}},
    };
}

Gateway::Gateway(
    Exchange& exchange, const std::vector<Instrument>& instruments, GatewayConfig config)
    : m_exchange(exchange),
      m_config(std::move(config)),
      m_instrument_store(instruments),
      m_next_trader(m_config.first_trader)
{
    for (const auto& instrument : m_instrument_store)
    {
        m_symbols[instrument.symbol] = &instrument;
    }
}

auto Gateway::on_bytes(ConnectionId id, std::string_view bytes, Ns now) -> Actions
{
    m_connections[id].buffer += bytes;
    while (true)
    {
        // looked up each time: handling a packet may close the connection
        auto found = m_connections.find(id);
        if (found == m_connections.end())
        {
            break;
        }
        auto unframed = soupbintcp::unframe(found->second.buffer);
        if (!unframed)
        {
            break;
        }
        std::string body(unframed->body);
        found->second.buffer.erase(0, unframed->consumed);
        if (!found->second.username)
        {
            login(id, body, now);
            continue;
        }
        auto& c = m_clients.at(*found->second.username);
        apply_step(c, c.session.receive(body, now), now);
    }
    return take();
}

void Gateway::on_disconnect(ConnectionId id)
{
    auto found = m_connections.find(id);
    if (found == m_connections.end())
    {
        return;
    }
    if (found->second.username)
    {
        auto& c = m_clients.at(*found->second.username);
        c.connection.reset();
        c.session.disconnected();
    }
    m_connections.erase(found);
}

auto Gateway::on_timer(Ns now) -> Actions
{
    for (auto& [username, c] : m_clients)
    {
        apply_step(c, c.session.on_timer(now), now);
    }
    return take();
}

auto Gateway::apply(const fault::Fault& fault, Ns now) -> Actions
{
    std::visit(
        detail::Overloaded{
            [&](const fault::Disconnect& f)
            {
                apply_step(client(f.username), {.close = true}, now);
            },
            [&](const fault::SkipSeq& f)
            {
                client(f.username).session.skip_outgoing(f.count);
            },
            [&](const fault::HoldAcks& f)
            {
                client(f.username).session.hold(true);
            },
            [&](const fault::ReleaseAcks& f)
            {
                auto& c = client(f.username);
                apply_step(c, c.session.release(now), now);
            },
            [&](const fault::RefuseLogons& f)
            {
                client(f.username).refuse_logons = f.count;
            },
        },
        fault);
    return take();
}

void Gateway::deliver(const ExecReport& report, Ns now)
{
    auto trader = m_traders.find(report.trader);
    if (trader != m_traders.end())
    {
        report_to(m_clients.at(trader->second), report, now);
    }
}

auto Gateway::take() -> Actions
{
    return std::exchange(m_out, {});
}

auto Gateway::trader_of(std::string_view username) const -> std::optional<TraderId>
{
    auto found = m_clients.find(std::string(username));
    if (found == m_clients.end())
    {
        return std::nullopt;
    }
    return found->second.trader;
}

auto Gateway::client(const std::string& username) -> Client&
{
    auto [it, inserted] = m_clients.try_emplace(
        username,
        Client{.session = soupbintcp::Session(m_config.session), .trader = m_next_trader});
    if (inserted)
    {
        m_traders[m_next_trader++] = username;
    }
    return it->second;
}

void Gateway::login(ConnectionId id, std::string_view body, Ns now)
{
    auto reply_and_close = [&](std::string bytes)
    {
        m_out.sends.push_back({.connection = id, .bytes = std::move(bytes)});
        m_out.closes.push_back(id);
        m_connections.erase(id);
    };
    auto request = decode_as<soupbintcp::LoginRequest>(body);
    auto username = request ? text(request->username) : "";
    if (username.empty())
    {
        return reply_and_close({});
    }
    auto& c = client(username);
    if (c.connection || c.refuse_logons > 0)
    {
        c.refuse_logons = std::max(0, c.refuse_logons - 1);
        return reply_and_close(soupbintcp::frame(encode(soupbintcp::LoginRejected{.reason = 'A'})));
    }
    auto step = c.session.login(*request, now);
    if (step.close)
    {
        return reply_and_close(std::move(step.bytes));
    }
    m_connections.at(id).username = username;
    c.connection = id;
    apply_step(c, std::move(step), now);
}

void Gateway::apply_step(Client& c, soupbintcp::Step step, Ns now)
{
    if (!step.bytes.empty() && c.connection)
    {
        m_out.sends.push_back({.connection = *c.connection, .bytes = std::move(step.bytes)});
    }
    if (step.close)
    {
        if (c.connection)
        {
            m_out.closes.push_back(*c.connection);
            m_connections.erase(*c.connection);
            c.connection.reset();
        }
        c.session.disconnected();
        return;
    }
    for (const auto& payload : step.app)
    {
        handle(c, payload, now);
    }
}

void Gateway::handle(Client& c, std::string_view payload, Ns now)
{
    auto message = decode_inbound(payload);
    // shortcut: messages we don't know are ignored; real OUCH servers close the connection
    if (!message)
    {
        return;
    }
    std::visit(
        detail::Overloaded{
            [&](const EnterOrder& m)
            {
                enter(c, m, now);
            },
            [&](const ReplaceOrder& m)
            {
                replace(c, m, now);
            },
            [&](const CancelOrder& m)
            {
                cancel(c, m, now);
            },
        },
        *message);
}

void Gateway::enter(Client& c, const EnterOrder& order, Ns now)
{
    auto token = text(order.order_token);
    // a blank or reused token can't be answered without confusing the client, so OUCH ignores it
    if (token.empty() || !c.tokens.insert(token).second)
    {
        return;
    }
    auto reject = [&](RejectReason reason)
    {
        send(
            c,
            Rejected{
                .timestamp = timestamp(now),
                .order_token = order.order_token,
                .reason = reject_code(reason),
            },
            now);
    };
    auto symbol = m_symbols.find(text(order.stock));
    if (symbol == m_symbols.end())
    {
        return reject(RejectReason::UNKNOWN_INSTRUMENT);
    }
    const auto& instrument = *symbol->second;
    auto side = m_config.codes.side.to_engine(std::string(1, order.side));
    auto tif = m_config.codes.time_in_force.to_engine(std::to_string(order.time_in_force));
    if (!side || !tif)
    {
        return reject(RejectReason::NONE);
    }
    auto price = to_engine_price(order.price, instrument.price_decimals);
    if (!price)
    {
        return reject(RejectReason::BAD_PRICE_TICK);
    }
    NewOrder request{
        .trader = c.trader,
        .instrument = instrument.id,
        .side = *side,
        .type = OrderType::LIMIT,
        .tif = *tif,
        .price = *price,
        .qty = order.shares,
        // display P: post-only
        .post_only = order.display == 'P',
    };
    submit(request, {.purpose = Purpose::ENTER, .order = order}, now);
}

void Gateway::replace(Client& c, const ReplaceOrder& request, Ns now)
{
    auto existing = c.orders.find(text(request.existing_order_token));
    auto token = text(request.replacement_order_token);
    // shortcut: a replace of a dead order or with a used token is ignored, as OUCH does
    if (existing == c.orders.end() || token.empty() || !c.tokens.insert(token).second)
    {
        return;
    }
    const auto& live = m_orders.at(existing->second);
    auto price = to_engine_price(request.price, live.decimals);
    if (!price)
    {
        send(
            c,
            Rejected{
                .timestamp = timestamp(now),
                .order_token = request.replacement_order_token,
                .reason = reject_code(RejectReason::BAD_PRICE_TICK),
            },
            now);
        return;
    }
    auto after = live.order;
    after.order_token = request.replacement_order_token;
    after.shares = request.shares;
    after.price = request.price;
    mirage::ReplaceOrder engine_request{
        .trader = c.trader,
        .order_id = existing->second,
        .price = *price,
        // OUCH shares are what should be open; the engine wants the order's new total
        .qty = live.cum + request.shares,
    };
    submit(engine_request, {.purpose = Purpose::REPLACE, .order = after}, now);
}

void Gateway::cancel(Client& c, const CancelOrder& request, Ns now)
{
    auto existing = c.orders.find(text(request.order_token));
    if (existing == c.orders.end())
    {
        return;
    }
    const auto& live = m_orders.at(existing->second);
    if (request.shares == 0)
    {
        mirage::CancelOrder engine_request{.trader = c.trader, .order_id = existing->second};
        submit(engine_request, {.purpose = Purpose::CANCEL, .order = live.order}, now);
        return;
    }
    if (request.shares >= live.leaves)
    {
        return;
    }
    mirage::ReplaceOrder engine_request{
        .trader = c.trader,
        .order_id = existing->second,
        .price = live.price,
        .qty = live.cum + request.shares,
    };
    submit(engine_request, {.purpose = Purpose::REDUCE, .order = live.order}, now);
}

void Gateway::submit(const Request& request, Intent intent, Ns now)
{
    auto id = m_next_client_order_id++;
    m_intents[id] = std::move(intent);
    auto stamped = request;
    std::visit(
        [&](auto& r)
        {
            r.client_order_id = id;
        },
        stamped);
    route(mirage::submit(m_exchange, stamped, now), now);
}

void Gateway::route(Delivery delivery, Ns now)
{
    for (auto& packet : delivery.packets)
    {
        m_out.packets.push_back(std::move(packet));
    }
    for (auto& report : delivery.execs)
    {
        auto trader = m_traders.find(report.trader);
        if (trader == m_traders.end())
        {
            m_out.execs.push_back(std::move(report));
            continue;
        }
        report_to(m_clients.at(trader->second), report, now);
    }
}

void Gateway::report_to(Client& c, const ExecReport& report, Ns now)
{
    auto stamp = timestamp(report.time);
    auto intent = m_intents.find(report.client_order_id);
    auto live = m_orders.find(report.order_id);
    switch (report.type)
    {
        case ExecType::NEW:
        {
            if (intent == m_intents.end())
            {
                return;
            }
            const auto& order = intent->second.order;
            const auto& instrument = *m_symbols.at(text(order.stock));
            m_orders[report.order_id] = LiveOrder{
                .order = order,
                .decimals = instrument.price_decimals,
                .price = report.price,
                .leaves = report.leaves_qty,
            };
            c.orders[text(order.order_token)] = report.order_id;
            send(
                c,
                Accepted{
                    .timestamp = stamp,
                    .order_token = order.order_token,
                    .side = order.side,
                    .shares = order.shares,
                    .stock = order.stock,
                    .price = order.price,
                    .time_in_force = order.time_in_force,
                    .firm = order.firm,
                    .display = order.display,
                    .order_reference_number = report.order_id,
                    .capacity = order.capacity,
                    .intermarket_sweep_eligibility = order.intermarket_sweep_eligibility,
                    .minimum_quantity = order.minimum_quantity,
                    .cross_type = order.cross_type,
                },
                now);
            m_intents.erase(intent);
            return;
        }
        case ExecType::REJECTED:
        {
            if (intent == m_intents.end())
            {
                return;
            }
            send(
                c,
                Rejected{
                    .timestamp = stamp,
                    .order_token = intent->second.order.order_token,
                    .reason = reject_code(report.reject_reason),
                },
                now);
            m_intents.erase(intent);
            return;
        }
        case ExecType::TRADE:
        {
            if (live == m_orders.end())
            {
                return;
            }
            live->second.leaves = report.leaves_qty;
            live->second.cum = report.cum_qty;
            send(
                c,
                Executed{
                    .timestamp = stamp,
                    .order_token = live->second.order.order_token,
                    .executed_shares = static_cast<std::uint32_t>(report.last_qty),
                    .execution_price = to_ouch_price(report.last_price, live->second.decimals),
                    .liquidity_flag = report.aggressor ? 'R' : 'A',
                    .match_number = report.trade_id,
                },
                now);
            if (report.leaves_qty == 0)
            {
                forget(c, report.order_id);
            }
            return;
        }
        case ExecType::CANCELED:
        {
            if (live == m_orders.end())
            {
                return;
            }
            send(
                c,
                Canceled{
                    .timestamp = stamp,
                    .order_token = live->second.order.order_token,
                    .decrement_shares = static_cast<std::uint32_t>(live->second.leaves),
                    .reason = cancel_code(report.cancel_reason),
                },
                now);
            forget(c, report.order_id);
            if (intent != m_intents.end())
            {
                m_intents.erase(intent);
            }
            return;
        }
        case ExecType::REPLACED:
        {
            if (intent == m_intents.end() || live == m_orders.end())
            {
                return;
            }
            auto& order = live->second;
            auto decrement = order.leaves - report.leaves_qty;
            order.leaves = report.leaves_qty;
            order.price = report.price;
            if (intent->second.purpose == Purpose::REDUCE)
            {
                send(
                    c,
                    Canceled{
                        .timestamp = stamp,
                        .order_token = order.order.order_token,
                        .decrement_shares = static_cast<std::uint32_t>(decrement),
                        .reason = cancel_code(CancelReason::REQUESTED),
                    },
                    now);
                m_intents.erase(intent);
                return;
            }
            auto previous = order.order.order_token;
            c.orders.erase(text(previous));
            order.order = intent->second.order;
            c.orders[text(order.order.order_token)] = report.order_id;
            send(
                c,
                Replaced{
                    .timestamp = stamp,
                    .replacement_order_token = order.order.order_token,
                    .side = order.order.side,
                    .shares = static_cast<std::uint32_t>(report.leaves_qty),
                    .stock = order.order.stock,
                    .price = order.order.price,
                    .time_in_force = order.order.time_in_force,
                    .firm = order.order.firm,
                    .display = order.order.display,
                    .order_reference_number = report.order_id,
                    .capacity = order.order.capacity,
                    .intermarket_sweep_eligibility = order.order.intermarket_sweep_eligibility,
                    .minimum_quantity = order.order.minimum_quantity,
                    .cross_type = order.order.cross_type,
                    .previous_order_token = previous,
                },
                now);
            m_intents.erase(intent);
            return;
        }
        case ExecType::CANCEL_REJECTED:
        {
            if (intent == m_intents.end())
            {
                return;
            }
            // OUCH has no cancel reject; only a failed replace gets an answer
            if (intent->second.purpose == Purpose::REPLACE)
            {
                send(
                    c,
                    Rejected{
                        .timestamp = stamp,
                        .order_token = intent->second.order.order_token,
                        .reason = reject_code(report.reject_reason),
                    },
                    now);
            }
            m_intents.erase(intent);
            return;
        }
    }
}

template <fixed_layout Message>
void Gateway::send(Client& c, const Message& message, Ns now)
{
    apply_step(c, c.session.send(encode(message), now), now);
}

void Gateway::forget(Client& c, OrderId order_id)
{
    auto live = m_orders.find(order_id);
    if (live == m_orders.end())
    {
        return;
    }
    c.orders.erase(text(live->second.order.order_token));
    m_orders.erase(live);
}

// O (other) and U (user requested) are OUCH's catch-alls
auto Gateway::reject_code(RejectReason reason) const -> char
{
    return m_config.codes.reject_reason.to_venue(reason).value_or("O").front();
}

auto Gateway::cancel_code(CancelReason reason) const -> char
{
    return m_config.codes.cancel_reason.to_venue(reason).value_or("U").front();
}

auto Gateway::timestamp(Ns time) const -> std::uint64_t
{
    return static_cast<std::uint64_t>(time - m_config.midnight);
}

}  // namespace mirage::ouch
