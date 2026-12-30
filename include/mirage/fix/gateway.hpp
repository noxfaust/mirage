#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

#include "mirage/exchange.hpp"
#include "mirage/fix/session.hpp"
#include "mirage/mapping.hpp"
#include "mirage/order_entry.hpp"

namespace mirage::fix
{

// Side, OrdType and TimeInForce as the FIX spec defines them
auto standard_codes() -> Codes;

struct GatewayConfig
{
    // our SenderCompID; clients must use it as their TargetCompID
    std::string comp_id = "MIRAGE";
    // high, so they never collide with traders a test injects through the backdoor; gateways
    // sharing an exchange need ranges that do not overlap
    TraderId first_trader = 0x8000'0000;
    Codes codes = standard_codes();
};

namespace fault
{

// drops the connection without a Logout, like a network failure
struct Disconnect
{
    std::string comp_id{};
};

struct SkipSeq
{
    std::string comp_id{};
    MsgSeqNum count = 1;
};

// acks and fills wait until ReleaseAcks
struct HoldAcks
{
    std::string comp_id{};
};

struct ReleaseAcks
{
    std::string comp_id{};
};

// the next `count` logons from this client get a Logout
struct RefuseLogons
{
    std::string comp_id{};
    int count = 1;
};

using Fault = std::variant<Disconnect, SkipSeq, HoldAcks, ReleaseAcks, RefuseLogons>;

}  // namespace fault

// FIX order entry for an exchange: any number of client sessions, FIX 4.2, 4.4 and 5.0 SP2
// (over FIXT.1.1), chosen by each client's Logon; knows nothing about sockets
class Gateway
{
public:
    Gateway(Exchange& exchange, const std::vector<Instrument>& instruments, GatewayConfig config);

    auto on_bytes(ConnectionId connection, std::string_view bytes, Ns now) -> Actions;
    void on_disconnect(ConnectionId connection);
    // session timers only; the exchange clock is the router's
    auto on_timer(Ns now) -> Actions;
    auto apply(const fault::Fault& fault, Ns now) -> Actions;
    void deliver(const ExecReport& report, Ns now);
    auto take() -> Actions;

    auto trader_of(std::string_view comp_id) const -> std::optional<TraderId>;

private:
    struct Connection
    {
        std::string buffer{};
        std::optional<std::string> comp_id{};
    };

    struct Client
    {
        Session session;
        TraderId trader = 0;
        std::optional<ConnectionId> connection{};
        int refuse_logons = 0;
        // live orders by their current ClOrdID
        std::unordered_map<std::string, OrderId> orders{};
    };

    struct LiveOrder
    {
        std::string comp_id{};
        std::string cl_ord_id{};
        std::string symbol{};
        int decimals = 0;
        Qty qty = 0;
        Qty cum = 0;
        // for AvgPx
        Price notional = 0;
    };

    // the request being handled, for reports that need fields the engine does not echo
    struct Pending
    {
        std::string type{};
        std::string cl_ord_id{};
        std::string orig_cl_ord_id{};
        std::string symbol{};
        std::string side = "1";
        std::string qty = "0";
    };

    auto client(const std::string& comp_id) -> Client&;
    void first_message(ConnectionId id, const Frame& frame, Ns now);
    void apply_step(Client& client, Step step, Ns now);
    void handle(Client& client, const Message& message, Ns now);
    void new_order(Client& client, const Message& message, Ns now);
    void cancel_or_replace(Client& client, const Message& message, Ns now);
    // refuses a request the gateway cannot even pass to the engine
    void reject(
        Client& client, const Message& message, std::string_view text, RejectReason reason, Ns now);
    void route(Delivery delivery, Ns now);
    void report_to(Client& client, const ExecReport& report, Ns now);
    void send(Client& client, Message message, Ns now);
    // also keeps the client's order book of ClOrdIDs up to date
    auto execution_report(Client& client, const ExecReport& report) -> Message;
    auto cancel_reject(const ExecReport& report) -> Message;

    Exchange& m_exchange;
    GatewayConfig m_config;
    std::unordered_map<std::string, const Instrument*> m_symbols;
    std::unordered_map<InstrumentId, const Instrument*> m_instruments;
    std::vector<Instrument> m_instrument_store;
    // ordered so timer output is deterministic
    std::map<std::string, Client> m_clients;
    std::unordered_map<TraderId, std::string> m_traders;
    std::unordered_map<ConnectionId, Connection> m_connections;
    std::unordered_map<OrderId, LiveOrder> m_orders;
    // shortcut: ClOrdIDs by engine token are kept for the day; trim if memory ever matters
    std::unordered_map<ClientOrderId, std::string> m_cl_ord_ids;
    std::optional<Pending> m_pending{};
    ClientOrderId m_next_token = 1;
    std::uint64_t m_next_exec_id = 1;
    TraderId m_next_trader;
    // everything waiting for the next call to hand out
    Actions m_out{};
};

}  // namespace mirage::fix
