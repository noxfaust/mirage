#include "mirage/fix/gateway.hpp"

#include <format>
#include <utility>

#include "mirage/detail/overloaded.hpp"

namespace mirage::fix
{

namespace
{

auto supported(std::string_view begin_string) -> bool
{
    return begin_string == "FIX.4.2" || begin_string == "FIX.4.4" || begin_string == "FIXT.1.1";
}

auto reject_text(RejectReason reason) -> std::string_view
{
    switch (reason)
    {
        case RejectReason::NONE:
            return "";
        case RejectReason::UNKNOWN_INSTRUMENT:
            return "unknown symbol";
        case RejectReason::UNKNOWN_ORDER:
            return "unknown order";
        case RejectReason::MARKET_CLOSED:
            return "market closed or halted";
        case RejectReason::BAD_PRICE_TICK:
            return "price is not on a tick";
        case RejectReason::BAD_QTY_LOT:
            return "quantity is not a whole number of lots";
        case RejectReason::QTY_OUT_OF_RANGE:
            return "quantity out of range";
        case RejectReason::PRICE_OUT_OF_BAND:
            return "price outside the allowed band";
        case RejectReason::ORDER_TYPE_NOT_ALLOWED:
            return "order type not allowed now";
        case RejectReason::POST_ONLY_WOULD_CROSS:
            return "post-only order would trade";
        case RejectReason::INJECTED:
            return "rejected by test";
        case RejectReason::RATE_LIMIT:
            return "rate limit";
    }
    return "rejected";
}

auto cancel_text(CancelReason reason) -> std::string_view
{
    switch (reason)
    {
        case CancelReason::NONE:
        case CancelReason::REQUESTED:
            return "";
        case CancelReason::UNFILLED:
            return "unfilled remainder cancelled";
        case CancelReason::SELF_TRADE:
            return "self-trade prevention";
        case CancelReason::EXCHANGE:
            return "cancelled by the exchange";
        case CancelReason::EXPIRED:
            return "expired";
    }
    return "";
}

// OrdRejReason; 4.2 has no 99 (other), so it gets 0 (broker or exchange option)
auto ord_rej_reason(const Codes& codes, RejectReason reason, bool fix42) -> std::string
{
    return std::string(codes.reject_reason.to_venue(reason).value_or(fix42 ? "0" : "99"));
}

auto exec_type(const ExecReport& report, bool fix42) -> std::string
{
    switch (report.type)
    {
        case ExecType::NEW:
            return "0";
        case ExecType::TRADE:
            // 4.2 reports fills as partial (1) or full (2); 4.4 and later use trade (F)
            if (fix42)
            {
                return report.leaves_qty == 0 ? "2" : "1";
            }
            return "F";
        case ExecType::CANCELED:
            return report.cancel_reason == CancelReason::EXPIRED ? "C" : "4";
        case ExecType::REPLACED:
            return "5";
        case ExecType::REJECTED:
        case ExecType::CANCEL_REJECTED:
            return "8";
    }
    return "0";
}

auto ord_status(const ExecReport& report, bool fix42) -> std::string
{
    if (report.type == ExecType::REJECTED)
    {
        return "8";
    }
    if (report.type == ExecType::CANCELED)
    {
        return report.cancel_reason == CancelReason::EXPIRED ? "C" : "4";
    }
    if (report.type == ExecType::REPLACED && fix42)
    {
        return "5";
    }
    if (report.leaves_qty == 0 && report.cum_qty > 0)
    {
        return "2";
    }
    return report.cum_qty > 0 ? "1" : "0";
}

auto avg_px(Price notional, Qty cum, int decimals) -> std::string
{
    if (cum == 0)
    {
        return "0";
    }
    double scale = 1;
    for (int i = 0; i < decimals; ++i)
    {
        scale *= 10;
    }
    return std::format(
        "{:.{}f}", static_cast<double>(notional) / static_cast<double>(cum) / scale, decimals + 4);
}

}  // namespace

auto standard_codes() -> Codes
{
    return {
        .side = {.codes = {{"1", Side::BUY}, {"2", Side::SELL}}},
        .order_type = {.codes = {{"1", OrderType::MARKET}, {"2", OrderType::LIMIT}}},
        .time_in_force =
            {.codes = {{"0", TimeInForce::DAY}, {"3", TimeInForce::IOC}, {"4", TimeInForce::FOK}}},
        .reject_reason =
            {.codes =
                 {{"1", RejectReason::UNKNOWN_INSTRUMENT},
                  {"2", RejectReason::MARKET_CLOSED},
                  {"3", RejectReason::QTY_OUT_OF_RANGE}}},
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
        m_instruments[instrument.id] = &instrument;
    }
}

auto Gateway::on_bytes(ConnectionId id, std::string_view bytes, Ns now) -> Actions
{
    m_connections[id].buffer += bytes;
    while (true)
    {
        // looked up each time: handling a message may close the connection
        auto found = m_connections.find(id);
        if (found == m_connections.end())
        {
            break;
        }
        auto frame = decode(found->second.buffer);
        if (frame.status == FrameStatus::INCOMPLETE)
        {
            break;
        }
        found->second.buffer.erase(0, frame.consumed);
        if (frame.status == FrameStatus::GARBLED)
        {
            continue;
        }
        if (!found->second.comp_id)
        {
            first_message(id, frame, now);
            continue;
        }
        auto& client = m_clients.at(*found->second.comp_id);
        apply_step(client, client.session.receive(frame.message, now), now);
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
    if (found->second.comp_id)
    {
        auto& client = m_clients.at(*found->second.comp_id);
        client.connection.reset();
        client.session.disconnected();
    }
    m_connections.erase(found);
}

auto Gateway::on_timer(Ns now) -> Actions
{
    for (auto& [comp_id, client] : m_clients)
    {
        apply_step(client, client.session.on_timer(now), now);
    }
    return take();
}

auto Gateway::apply(const fault::Fault& fault, Ns now) -> Actions
{
    std::visit(
        detail::Overloaded{
            [&](const fault::Disconnect& f)
            {
                auto& c = client(f.comp_id);
                if (c.connection)
                {
                    m_out.closes.push_back(*c.connection);
                    m_connections.erase(*c.connection);
                    c.connection.reset();
                    c.session.disconnected();
                }
            },
            [&](const fault::SkipSeq& f)
            {
                client(f.comp_id).session.skip_outgoing(f.count);
            },
            [&](const fault::HoldAcks& f)
            {
                client(f.comp_id).session.hold(true);
            },
            [&](const fault::ReleaseAcks& f)
            {
                auto& c = client(f.comp_id);
                apply_step(c, c.session.release(now), now);
            },
            [&](const fault::RefuseLogons& f)
            {
                client(f.comp_id).refuse_logons = f.count;
            },
        },
        fault);
    return take();
}

auto Gateway::trader_of(std::string_view comp_id) const -> std::optional<TraderId>
{
    auto found = m_clients.find(std::string(comp_id));
    if (found == m_clients.end())
    {
        return std::nullopt;
    }
    return found->second.trader;
}

auto Gateway::client(const std::string& comp_id) -> Client&
{
    auto [it, inserted] = m_clients.try_emplace(
        comp_id, Client{.session = Session(m_config.comp_id, comp_id), .trader = m_next_trader});
    if (inserted)
    {
        m_traders[m_next_trader++] = comp_id;
    }
    return it->second;
}

void Gateway::first_message(ConnectionId id, const Frame& frame, Ns now)
{
    auto close = [&]
    {
        m_out.closes.push_back(id);
        m_connections.erase(id);
    };
    const auto& message = frame.message;
    auto sender = find(message, 49);
    auto target = find(message, 56);
    // not a Logon to us in a version we speak: close without a word, as FIX acceptors do
    if (message.type != "A" || !supported(frame.begin_string) || !sender || sender->empty() ||
        target != m_config.comp_id)
    {
        return close();
    }
    auto& c = client(std::string(*sender));
    if (c.connection)
    {
        return close();
    }
    if (c.refuse_logons > 0)
    {
        --c.refuse_logons;
        auto step = c.session.refuse(frame.begin_string, "logon refused", now);
        m_out.sends.push_back({.connection = id, .bytes = std::move(step.bytes)});
        return close();
    }
    auto step = c.session.logon(message, frame.begin_string, now);
    if (step.close)
    {
        m_out.sends.push_back({.connection = id, .bytes = std::move(step.bytes)});
        return close();
    }
    m_connections.at(id).comp_id = std::string(*sender);
    c.connection = id;
    apply_step(c, std::move(step), now);
}

void Gateway::apply_step(Client& client, Step step, Ns now)
{
    if (!step.bytes.empty() && client.connection)
    {
        m_out.sends.push_back({.connection = *client.connection, .bytes = std::move(step.bytes)});
    }
    if (step.close)
    {
        if (client.connection)
        {
            m_out.closes.push_back(*client.connection);
            m_connections.erase(*client.connection);
            client.connection.reset();
        }
        return;
    }
    for (const auto& message : step.app)
    {
        handle(client, message, now);
    }
}

void Gateway::handle(Client& client, const Message& message, Ns now)
{
    if (message.type == "D")
    {
        new_order(client, message, now);
    }
    else if (message.type == "F" || message.type == "G")
    {
        cancel_or_replace(client, message, now);
    }
    else
    {
        Message business_reject{
            .type = "j",
            .fields = {
                {45, std::string(find(message, 34).value_or("0"))},
                {372, message.type},
                {380, "3"},
                {58, "unsupported message type"},
            }};
        send(client, std::move(business_reject), now);
    }
    m_pending.reset();
}

void Gateway::new_order(Client& client, const Message& message, Ns now)
{
    m_pending = Pending{
        .type = "D",
        .cl_ord_id = std::string(find(message, 11).value_or("NONE")),
        .symbol = std::string(find(message, 55).value_or("NONE")),
        .side = std::string(find(message, 54).value_or("1")),
        .qty = std::string(find(message, 38).value_or("0")),
    };
    auto fail = [&](std::string_view text, RejectReason reason = RejectReason::NONE)
    {
        reject(client, message, text, reason, now);
    };

    auto cl_ord_id = find(message, 11);
    if (!cl_ord_id || cl_ord_id->empty())
    {
        return fail("ClOrdID missing");
    }
    if (client.orders.contains(std::string(*cl_ord_id)))
    {
        return fail("duplicate ClOrdID");
    }
    auto symbol = m_symbols.find(m_pending->symbol);
    if (symbol == m_symbols.end())
    {
        return fail("unknown symbol", RejectReason::UNKNOWN_INSTRUMENT);
    }
    const auto& instrument = *symbol->second;
    const auto& codes = m_config.codes;
    auto side = codes.side.to_engine(find(message, 54).value_or(""));
    if (!side)
    {
        return fail("unknown Side");
    }
    auto qty = find_int(message, 38);
    if (!qty)
    {
        return fail("OrderQty missing");
    }
    auto type = codes.order_type.to_engine(find(message, 40).value_or(""));
    if (!type)
    {
        return fail("unknown OrdType");
    }
    // a missing TimeInForce means day, whatever code the venue uses for it
    auto tif = find(message, 59) ? codes.time_in_force.to_engine(*find(message, 59))
                                 : std::optional(TimeInForce::DAY);
    if (!tif)
    {
        return fail("unknown TimeInForce");
    }
    bool is_limit = type == OrderType::LIMIT;
    Price price = 0;
    if (is_limit)
    {
        auto parsed = parse_price(find(message, 44).value_or(""), instrument.price_decimals);
        if (!parsed)
        {
            return fail(
                std::format(
                    "Price missing or with more than {} decimals", instrument.price_decimals));
        }
        price = *parsed;
    }

    auto token = m_next_token++;
    m_cl_ord_ids[token] = std::string(*cl_ord_id);
    NewOrder order{
        .trader = client.trader,
        .client_order_id = token,
        .instrument = instrument.id,
        .side = *side,
        .type = *type,
        .tif = *tif,
        .price = price,
        .qty = *qty,
        // ExecInst 6: participate, don't initiate
        .post_only = find(message, 18).value_or("").find('6') != std::string_view::npos,
    };
    route(submit(m_exchange, order, now), now);
}

void Gateway::cancel_or_replace(Client& client, const Message& message, Ns now)
{
    bool is_replace = message.type == "G";
    m_pending = Pending{
        .type = message.type,
        .cl_ord_id = std::string(find(message, 11).value_or("NONE")),
        .orig_cl_ord_id = std::string(find(message, 41).value_or("NONE")),
        .symbol = std::string(find(message, 55).value_or("NONE")),
    };
    auto fail = [&](std::string_view text, RejectReason reason = RejectReason::NONE)
    {
        reject(client, message, text, reason, now);
    };
    auto cl_ord_id = find(message, 11);
    if (!cl_ord_id || cl_ord_id->empty() || !find(message, 41))
    {
        return fail("ClOrdID and OrigClOrdID are required");
    }
    auto live = client.orders.find(m_pending->orig_cl_ord_id);
    OrderId order_id = live == client.orders.end() ? 0 : live->second;
    auto token = m_next_token++;
    m_cl_ord_ids[token] = std::string(*cl_ord_id);

    if (!is_replace)
    {
        CancelOrder cancel{.trader = client.trader, .client_order_id = token, .order_id = order_id};
        route(submit(m_exchange, cancel, now), now);
        return;
    }
    auto qty = find_int(message, 38);
    int decimals = order_id ? m_orders.at(order_id).decimals : 0;
    if (auto symbol = m_symbols.find(m_pending->symbol); !order_id && symbol != m_symbols.end())
    {
        decimals = symbol->second->price_decimals;
    }
    // shortcut: replace needs a price, so market orders cannot be amended; they never rest anyway
    auto price = parse_price(find(message, 44).value_or(""), decimals);
    if (!qty || !price)
    {
        return fail(
            std::format("OrderQty and Price with at most {} decimals are required", decimals));
    }
    ReplaceOrder replace{
        .trader = client.trader,
        .client_order_id = token,
        .order_id = order_id,
        .price = *price,
        .qty = *qty,
    };
    route(submit(m_exchange, replace, now), now);
}

void Gateway::reject(
    Client& client, const Message& message, std::string_view text, RejectReason reason, Ns now)
{
    bool fix42 = client.session.begin_string() == "FIX.4.2";
    const auto& pending = *m_pending;
    if (message.type != "D")
    {
        Message cancel_reject{
            .type = "9",
            .fields = {
                {37, "NONE"},
                {11, pending.cl_ord_id},
                {41, pending.orig_cl_ord_id},
                {39, "8"},
                {434, message.type == "G" ? "2" : "1"},
                {102, reason == RejectReason::UNKNOWN_ORDER ? "1" : "2"},
                {58, std::string(text)},
            }};
        send(client, std::move(cancel_reject), now);
        return;
    }
    Message report{.type = "8"};
    report.fields = {
        {37, "NONE"},
        {11, pending.cl_ord_id},
        {17, std::to_string(m_next_exec_id++)},
    };
    if (fix42)
    {
        report.fields.push_back({20, "0"});
    }
    report.fields.insert(
        report.fields.end(), {
                                 {150, "8"},
                                 {39, "8"},
                                 {103, ord_rej_reason(m_config.codes, reason, fix42)},
                                 {55, pending.symbol},
                                 {54, pending.side},
                                 {38, pending.qty},
                                 {151, "0"},
                                 {14, "0"},
                                 {6, "0"},
                                 {60, format_time(now)},
                                 {58, std::string(text)},
                             });
    send(client, std::move(report), now);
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

void Gateway::report_to(Client& client, const ExecReport& report, Ns now)
{
    auto message = report.type == ExecType::CANCEL_REJECTED ? cancel_reject(report)
                                                            : execution_report(client, report);
    send(client, std::move(message), now);
}

void Gateway::send(Client& client, Message message, Ns now)
{
    apply_step(client, client.session.send(std::move(message), now), now);
}

auto Gateway::execution_report(Client& client, const ExecReport& report) -> Message
{
    bool fix42 = client.session.begin_string() == "FIX.4.2";
    auto token = m_cl_ord_ids.find(report.client_order_id);
    std::string cl_ord_id = token == m_cl_ord_ids.end() ? "NONE" : token->second;
    auto instrument = m_instruments.find(report.instrument);

    if (report.type == ExecType::NEW)
    {
        m_orders[report.order_id] = LiveOrder{
            .comp_id = m_traders.at(report.trader),
            .cl_ord_id = cl_ord_id,
            .symbol = instrument->second->symbol,
            .decimals = instrument->second->price_decimals,
            .qty = report.leaves_qty + report.cum_qty,
        };
        client.orders[cl_ord_id] = report.order_id;
    }
    auto live = m_orders.find(report.order_id);
    LiveOrder fallback{
        .symbol = instrument != m_instruments.end() ? instrument->second->symbol
                                                    : (m_pending ? m_pending->symbol : "NONE"),
        .decimals = instrument != m_instruments.end() ? instrument->second->price_decimals : 0,
    };
    auto& order = live != m_orders.end() ? live->second : fallback;

    // a cancel or replace answer carries the request's ClOrdID and points back at the order's
    std::optional<std::string> orig_cl_ord_id;
    bool answer = report.type == ExecType::CANCELED || report.type == ExecType::REPLACED;
    if (answer && live != m_orders.end() && cl_ord_id != order.cl_ord_id)
    {
        orig_cl_ord_id = order.cl_ord_id;
    }
    if (report.type == ExecType::REPLACED && live != m_orders.end())
    {
        client.orders.erase(order.cl_ord_id);
        client.orders[cl_ord_id] = report.order_id;
        order.cl_ord_id = cl_ord_id;
        order.qty = report.leaves_qty + report.cum_qty;
    }
    if (report.type == ExecType::TRADE)
    {
        order.notional += report.last_price * report.last_qty;
        order.cum = report.cum_qty;
    }
    if (!answer && live != m_orders.end())
    {
        // unsolicited reports (fills, expiry) use the order's current ClOrdID
        cl_ord_id = order.cl_ord_id;
    }

    Message message{.type = "8"};
    auto& f = message.fields;
    f.push_back({37, report.order_id ? std::to_string(report.order_id) : "NONE"});
    f.push_back({11, cl_ord_id});
    if (orig_cl_ord_id)
    {
        f.push_back({41, *orig_cl_ord_id});
    }
    f.push_back({17, std::to_string(m_next_exec_id++)});
    if (fix42)
    {
        f.push_back({20, "0"});
    }
    f.push_back({150, exec_type(report, fix42)});
    f.push_back({39, ord_status(report, fix42)});
    if (report.type == ExecType::REJECTED)
    {
        f.push_back({103, ord_rej_reason(m_config.codes, report.reject_reason, fix42)});
    }
    f.push_back({55, order.symbol});
    f.push_back({54, std::string(m_config.codes.side.to_venue(report.side).value_or(""))});
    auto qty =
        report.type == ExecType::REJECTED && m_pending ? m_pending->qty : std::to_string(order.qty);
    f.push_back({38, qty});
    if (report.price != 0)
    {
        f.push_back({44, format_price(report.price, order.decimals)});
    }
    if (report.type == ExecType::TRADE)
    {
        f.push_back({32, std::to_string(report.last_qty)});
        f.push_back({31, format_price(report.last_price, order.decimals)});
    }
    f.push_back({151, std::to_string(report.leaves_qty)});
    f.push_back({14, std::to_string(report.cum_qty)});
    f.push_back({6, avg_px(order.notional, report.cum_qty, order.decimals)});
    f.push_back({60, format_time(report.time)});
    auto text = report.type == ExecType::REJECTED ? reject_text(report.reject_reason)
                                                  : cancel_text(report.cancel_reason);
    if (!text.empty())
    {
        f.push_back({58, std::string(text)});
    }

    bool done = report.type == ExecType::CANCELED ||
                (report.type == ExecType::TRADE && report.leaves_qty == 0);
    if (done && live != m_orders.end())
    {
        client.orders.erase(order.cl_ord_id);
        m_orders.erase(live);
    }
    return message;
}

auto Gateway::cancel_reject(const ExecReport& report) -> Message
{
    auto token = m_cl_ord_ids.find(report.client_order_id);
    auto live = m_orders.find(report.order_id);
    std::string status = "8";
    if (live != m_orders.end())
    {
        status = live->second.cum > 0 ? "1" : "0";
    }
    return {
        .type = "9",
        .fields = {
            {37, live != m_orders.end() ? std::to_string(report.order_id) : "NONE"},
            {11, token == m_cl_ord_ids.end() ? "NONE" : token->second},
            {41, m_pending ? m_pending->orig_cl_ord_id : "NONE"},
            {39, status},
            {434, m_pending && m_pending->type == "G" ? "2" : "1"},
            {102, report.reject_reason == RejectReason::UNKNOWN_ORDER ? "1" : "2"},
            {58, std::string(reject_text(report.reject_reason))},
        }};
}

}  // namespace mirage::fix
