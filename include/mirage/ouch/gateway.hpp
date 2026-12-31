#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#include "mirage/exchange.hpp"
#include "mirage/mapping.hpp"
#include "mirage/order_entry.hpp"
#include "mirage/ouch/message.hpp"
#include "mirage/soupbintcp/session.hpp"

namespace mirage::ouch
{

// sides B, S, T (short) and E (short exempt); time in force 0 is IOC, 99998 and 99999 are day
auto standard_codes() -> Codes;

struct GatewayConfig
{
    // the SoupBinTCP session id clients see; a login asking for another one is refused
    std::string session = "1";
    // must not overlap the ranges of other gateways on the same exchange
    TraderId first_trader = 0x9000'0000;
    // OUCH timestamps count from here
    Ns midnight = 0;
    // time in force goes through these as decimal text, e.g. "99998"
    Codes codes = standard_codes();
};

namespace fault
{

// drops the connection without a word, like a network failure
struct Disconnect
{
    std::string username{};
};

// the next `count` messages are lost on the wire; a client sees them only by logging in again
struct SkipSeq
{
    std::string username{};
    std::uint64_t count = 1;
};

// acks and fills wait until ReleaseAcks
struct HoldAcks
{
    std::string username{};
};

struct ReleaseAcks
{
    std::string username{};
};

// the next `count` logins from this user get Login Rejected
struct RefuseLogons
{
    std::string username{};
    int count = 1;
};

using Fault = std::variant<Disconnect, SkipSeq, HoldAcks, ReleaseAcks, RefuseLogons>;

}  // namespace fault

// OUCH 4.2 order entry over SoupBinTCP; any username logs in and is its own trader; knows
// nothing about sockets
class Gateway
{
public:
    Gateway(Exchange& exchange, const std::vector<Instrument>& instruments, GatewayConfig config);

    auto on_bytes(ConnectionId connection, std::string_view bytes, Ns now) -> Actions;
    void on_disconnect(ConnectionId connection);
    auto on_timer(Ns now) -> Actions;
    auto apply(const fault::Fault& fault, Ns now) -> Actions;
    void deliver(const ExecReport& report, Ns now);
    auto take() -> Actions;

    auto trader_of(std::string_view username) const -> std::optional<TraderId>;

private:
    struct Connection
    {
        std::string buffer{};
        std::optional<std::string> username{};
    };

    struct Client
    {
        soupbintcp::Session session;
        TraderId trader = 0;
        std::optional<ConnectionId> connection{};
        int refuse_logons = 0;
        // OUCH ignores a token used before today, live or not
        std::unordered_set<std::string> tokens{};
        // live orders by their current token
        std::unordered_map<std::string, OrderId> orders{};
    };

    enum class Purpose
    {
        ENTER,
        REPLACE,
        // a cancel that leaves some shares open; the engine sees it as a replace
        REDUCE,
        CANCEL,
    };

    // what an engine request was for, by its client order id
    struct Intent
    {
        Purpose purpose = Purpose::ENTER;
        // the order as entered, or as it should look after a replace
        EnterOrder order{};
    };

    struct LiveOrder
    {
        // as entered, with token, shares and price updated by replaces
        EnterOrder order{};
        int decimals = 0;
        Price price = 0;
        Qty leaves = 0;
        Qty cum = 0;
    };

    auto client(const std::string& username) -> Client&;
    void login(ConnectionId id, std::string_view body, Ns now);
    void apply_step(Client& client, soupbintcp::Step step, Ns now);
    void handle(Client& client, std::string_view payload, Ns now);
    void enter(Client& client, const EnterOrder& order, Ns now);
    void replace(Client& client, const ReplaceOrder& request, Ns now);
    void cancel(Client& client, const CancelOrder& request, Ns now);
    void submit(const Request& request, Intent intent, Ns now);
    void route(Delivery delivery, Ns now);
    void report_to(Client& client, const ExecReport& report, Ns now);
    template <fixed_layout Message>
    void send(Client& client, const Message& message, Ns now);
    void forget(Client& client, OrderId order_id);
    auto timestamp(Ns time) const -> std::uint64_t;
    auto reject_code(RejectReason reason) const -> char;
    auto cancel_code(CancelReason reason) const -> char;

    Exchange& m_exchange;
    GatewayConfig m_config;
    std::vector<Instrument> m_instrument_store;
    std::unordered_map<std::string, const Instrument*> m_symbols;
    // ordered so timer output is deterministic
    std::map<std::string, Client> m_clients;
    std::unordered_map<TraderId, std::string> m_traders;
    std::unordered_map<ConnectionId, Connection> m_connections;
    std::unordered_map<OrderId, LiveOrder> m_orders;
    std::unordered_map<ClientOrderId, Intent> m_intents;
    ClientOrderId m_next_client_order_id = 1;
    TraderId m_next_trader;
    Actions m_out{};
};

}  // namespace mirage::ouch
