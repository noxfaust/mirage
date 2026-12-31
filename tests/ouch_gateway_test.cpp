#include <string>
#include <variant>
#include <vector>

#include "mirage/fix/gateway.hpp"
#include "mirage/ouch/gateway.hpp"
#include "mirage/router.hpp"
#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

namespace
{

constexpr Ns second = 1'000'000'000;

struct OuchClient
{
    ouch::Gateway* gateway = nullptr;
    ConnectionId connection = 1;
    std::string username = "ALICE";
    bool closed = false;

    // each packet's type byte and payload
    auto take(const Actions& actions) -> std::vector<std::string>
    {
        std::string bytes;
        for (const auto& out : actions.sends)
        {
            if (out.connection == connection)
            {
                bytes += out.bytes;
            }
        }
        for (auto id : actions.closes)
        {
            closed = closed || id == connection;
        }
        std::vector<std::string> bodies;
        while (auto unframed = soupbintcp::unframe(bytes))
        {
            bodies.emplace_back(unframed->body);
            bytes.erase(0, unframed->consumed);
        }
        return bodies;
    }

    auto login(std::uint64_t next = 0, Ns now = 0) -> std::vector<std::string>
    {
        soupbintcp::LoginRequest request{
            .username = alpha<6>(username),
            .password = alpha<10>(""),
            .requested_session = alpha<10>(""),
            .requested_sequence_number = soupbintcp::numeric<20>(next),
        };
        return take(gateway->on_bytes(connection, soupbintcp::frame(encode(request)), now));
    }

    template <typename Message>
    auto send(const Message& message, Ns now = 0) -> Actions
    {
        return gateway->on_bytes(
            connection, soupbintcp::frame(soupbintcp::UNSEQUENCED_DATA, encode(message)), now);
    }

    template <typename Message>
    auto ask(const Message& message, Ns now = 0) -> std::vector<std::string>
    {
        return take(send(message, now));
    }
};

// "A" for Login Accepted, "S:E" for an Executed in a sequenced packet
auto kinds(const std::vector<std::string>& bodies) -> std::vector<std::string>
{
    std::vector<std::string> result;
    for (const auto& body : bodies)
    {
        result.push_back(
            body.size() > 1 && body[0] == 'S' ? std::string("S:") + body[1] : body.substr(0, 1));
    }
    return result;
}

template <typename Message>
auto as(const std::string& body) -> Message
{
    return std::get<Message>(*ouch::decode_outbound(body.substr(1)));
}

auto enter(std::string token, char side, std::uint32_t price, std::uint32_t shares)
    -> ouch::EnterOrder
{
    return {
        .order_token = alpha<14>(token),
        .side = side,
        .shares = shares,
        .stock = alpha<8>("ACME"),
        .price = price,
    };
}

}  // namespace

int main()
{
    std::vector<Instrument> instruments{{.id = 1, .symbol = "ACME", .price_decimals = 2}};
    auto exchange = [&]
    {
        return Exchange{.engine = Engine(instruments)};
    };

    // login, then an order rests and is acknowledged with OUCH's 4 decimal price
    {
        auto ex = exchange();
        ouch::Gateway gateway(ex, instruments, {.midnight = 100});
        OuchClient alice{.gateway = &gateway};
        auto login = alice.login();
        expect(kinds(login), {"A"});
        expect(login[0], std::string("A         1                   1"));
        auto out = alice.ask(enter("a1", 'B', 1'250'000, 10), 600);
        expect(kinds(out), {"S:A"});
        auto accepted = as<ouch::Accepted>(out[0]);
        expect(trimmed(accepted.order_token), std::string_view("a1"));
        expect(accepted.price, std::uint32_t{1'250'000});
        expect(accepted.timestamp, std::uint64_t{500});
        expect(accepted.order_reference_number > 0, true);
        expect(ex.engine.best(1, Side::BUY), std::optional<Price>(12500));
    }

    // a trade reaches both sides with the right liquidity flags
    {
        auto ex = exchange();
        ouch::Gateway gateway(ex, instruments, {});
        OuchClient alice{.gateway = &gateway};
        OuchClient bob{.gateway = &gateway, .connection = 2, .username = "BOB"};
        alice.login();
        bob.login();
        alice.send(enter("a1", 'S', 1'250'000, 10));
        auto actions = bob.send(enter("b1", 'B', 1'260'000, 4));
        auto to_bob = bob.take(actions);
        auto to_alice = alice.take(actions);
        expect(kinds(to_bob), {"S:A", "S:E"});
        expect(kinds(to_alice), {"S:E"});
        expect(as<ouch::Executed>(to_bob[1]).liquidity_flag, 'R');
        expect(as<ouch::Executed>(to_alice[0]).liquidity_flag, 'A');
        expect(as<ouch::Executed>(to_alice[0]).execution_price, std::uint32_t{1'250'000});
        expect(as<ouch::Executed>(to_alice[0]).executed_shares, std::uint32_t{4});
    }

    // replace, cut down, then cancel the rest
    {
        auto ex = exchange();
        ouch::Gateway gateway(ex, instruments, {});
        OuchClient alice{.gateway = &gateway};
        alice.login();
        alice.ask(enter("a1", 'B', 1'250'000, 10));
        auto replaced = alice.ask(
            ouch::ReplaceOrder{
                .existing_order_token = alpha<14>("a1"),
                .replacement_order_token = alpha<14>("a2"),
                .shares = 8,
                .price = 1'240'000,
            });
        expect(kinds(replaced), {"S:U"});
        expect(
            trimmed(as<ouch::Replaced>(replaced[0]).previous_order_token), std::string_view("a1"));
        expect(as<ouch::Replaced>(replaced[0]).shares, std::uint32_t{8});
        expect(ex.engine.best(1, Side::BUY), std::optional<Price>(12400));

        auto reduced = alice.ask(ouch::CancelOrder{.order_token = alpha<14>("a2"), .shares = 3});
        expect(kinds(reduced), {"S:C"});
        expect(as<ouch::Canceled>(reduced[0]).decrement_shares, std::uint32_t{5});

        auto canceled = alice.ask(ouch::CancelOrder{.order_token = alpha<14>("a2")});
        expect(kinds(canceled), {"S:C"});
        expect(as<ouch::Canceled>(canceled[0]).decrement_shares, std::uint32_t{3});
        expect(as<ouch::Canceled>(canceled[0]).reason, 'U');
        expect(ex.engine.best(1, Side::BUY), std::optional<Price>());
        // the old token is dead, so OUCH ignores it
        expect(kinds(alice.ask(ouch::CancelOrder{.order_token = alpha<14>("a1")})).empty(), true);
    }

    // rejects, ignored duplicates and venue codes
    {
        auto ex = exchange();
        ouch::Gateway gateway(ex, instruments, {});
        OuchClient alice{.gateway = &gateway};
        alice.login();
        auto unknown = enter("a1", 'B', 1'250'000, 10);
        unknown.stock = alpha<8>("NOPE");
        expect(as<ouch::Rejected>(alice.ask(unknown)[0]).reason, 'S');
        // 125.0050 is finer than the instrument's 2 decimals
        expect(as<ouch::Rejected>(alice.ask(enter("a2", 'B', 1'250'050, 10))[0]).reason, 'X');
        expect(as<ouch::Rejected>(alice.ask(enter("a3", 'X', 1'250'000, 10))[0]).reason, 'O');
        // T is a short sale, which the engine sees as a sell
        expect(kinds(alice.ask(enter("a4", 'T', 1'250'000, 10))), {"S:A"});
        expect(ex.engine.best(1, Side::SELL), std::optional<Price>(12500));
        expect(kinds(alice.ask(enter("a4", 'B', 1'240'000, 10))).empty(), true);
    }

    // a venue's own reject code
    {
        auto ex = exchange();
        auto codes = ouch::standard_codes();
        codes.reject_reason.codes = {{"P", RejectReason::BAD_PRICE_TICK}};
        ouch::Gateway gateway(ex, instruments, {.codes = codes});
        OuchClient alice{.gateway = &gateway};
        alice.login();
        expect(as<ouch::Rejected>(alice.ask(enter("a1", 'B', 1'250'050, 10))[0]).reason, 'P');
    }

    // an IOC that can't fill is accepted, then cancelled
    {
        auto ex = exchange();
        ouch::Gateway gateway(ex, instruments, {});
        OuchClient alice{.gateway = &gateway};
        alice.login();
        auto ioc = enter("a1", 'B', 1'250'000, 10);
        ioc.time_in_force = ouch::IMMEDIATE_OR_CANCEL;
        auto out = alice.ask(ioc);
        expect(kinds(out), {"S:A", "S:C"});
        expect(as<ouch::Canceled>(out[1]).reason, 'I');
        expect(as<ouch::Canceled>(out[1]).decrement_shares, std::uint32_t{10});
    }

    // logging in again replays from the requested message, or only new ones for 0
    {
        auto ex = exchange();
        ouch::Gateway gateway(ex, instruments, {});
        OuchClient alice{.gateway = &gateway};
        alice.login();
        alice.ask(enter("a1", 'B', 1'250'000, 10));
        alice.ask(enter("a2", 'B', 1'240'000, 10));
        gateway.on_disconnect(alice.connection);
        alice.connection = 2;
        auto replay = alice.login(2);
        expect(kinds(replay), {"A", "S:A"});
        expect(replay[0].substr(11), std::string("                   2"));
        expect(trimmed(as<ouch::Accepted>(replay[1]).order_token), std::string_view("a2"));
        gateway.on_disconnect(alice.connection);
        alice.connection = 3;
        expect(kinds(alice.login(0)), {"A"});
    }

    // a lost message is only seen by logging in again
    {
        auto ex = exchange();
        ouch::Gateway gateway(ex, instruments, {});
        OuchClient alice{.gateway = &gateway};
        alice.login();
        gateway.apply(ouch::fault::SkipSeq{.username = "ALICE"}, 0);
        expect(kinds(alice.ask(enter("a1", 'B', 1'250'000, 10))).empty(), true);
        alice.take(gateway.apply(ouch::fault::Disconnect{.username = "ALICE"}, 0));
        expect(alice.closed, true);
        alice.connection = 2;
        expect(kinds(alice.login(1)), {"A", "S:A"});
    }

    // held acks, refused logins, a second login for the same user
    {
        auto ex = exchange();
        ouch::Gateway gateway(ex, instruments, {});
        OuchClient alice{.gateway = &gateway};
        gateway.apply(ouch::fault::RefuseLogons{.username = "ALICE"}, 0);
        expect(alice.login(), {std::string("JA")});
        expect(alice.closed, true);
        alice.connection = 2;
        alice.closed = false;
        alice.login();
        gateway.apply(ouch::fault::HoldAcks{.username = "ALICE"}, 0);
        expect(kinds(alice.ask(enter("a1", 'B', 1'250'000, 10))).empty(), true);
        expect(
            kinds(alice.take(gateway.apply(ouch::fault::ReleaseAcks{.username = "ALICE"}, 0))),
            {"S:A"});
        OuchClient twin{.gateway = &gateway, .connection = 3};
        expect(twin.login(), {std::string("JA")});
    }

    // heartbeats after a quiet second; a client silent for 15 seconds is dropped
    {
        auto ex = exchange();
        ouch::Gateway gateway(ex, instruments, {});
        OuchClient alice{.gateway = &gateway};
        alice.login();
        expect(kinds(alice.take(gateway.on_timer(second / 2))).empty(), true);
        expect(kinds(alice.take(gateway.on_timer(second))), {"H"});
        alice.take(gateway.on_bytes(
            alice.connection, soupbintcp::frame(soupbintcp::CLIENT_HEARTBEAT), 10 * second));
        expect(alice.closed, false);
        alice.take(gateway.on_timer(26 * second));
        expect(alice.closed, true);
    }

    // a fill for a trader this gateway doesn't own goes to the router
    {
        auto ex = exchange();
        ouch::Gateway gateway(ex, instruments, {});
        OuchClient alice{.gateway = &gateway};
        alice.login();
        control(
            ex,
            backdoor::InjectOrder{
                .order =
                    {.trader = 9, .instrument = 1, .side = Side::SELL, .price = 12500, .qty = 5}},
            0);
        auto actions = alice.send(enter("a1", 'B', 1'250'000, 5));
        expect(actions.execs.size(), std::size_t{1});
        expect(actions.execs[0].trader, TraderId{9});
    }

    // a FIX seller and an OUCH buyer trade, and the router tells the FIX side
    {
        auto ex = exchange();
        fix::Gateway fix_gateway(ex, instruments, {});
        ouch::Gateway ouch_gateway(ex, instruments, {});
        Router router(ex, fix_gateway, ouch_gateway);
        auto fix_send = [&, seq = 1](std::string type, std::vector<fix::Field> fields) mutable
        {
            fix::Message m{
                .type = std::move(type),
                .fields =
                    {{49, "SELLER"},
                     {56, "MIRAGE"},
                     {34, std::to_string(seq++)},
                     {52, fix::format_time(0)}},
            };
            m.fields.insert(m.fields.end(), fields.begin(), fields.end());
            return fix_gateway.on_bytes(7, fix::encode("FIX.4.4", m), 0);
        };
        fix_send("A", {{98, "0"}, {108, "30"}});
        fix_send("D", {{11, "s1"}, {55, "ACME"}, {54, "2"}, {38, "10"}, {40, "2"}, {44, "125.00"}});
        OuchClient bob{.gateway = &ouch_gateway, .username = "BOB"};
        bob.login();
        auto actions = bob.send(enter("b1", 'B', 1'250'000, 4));
        expect(kinds(bob.take(actions)), {"S:A", "S:E"});
        router.route(actions, 0);
        auto to_seller = decoded(fix_gateway.take().sends.at(0).bytes);
        expect(msg_types(to_seller), {"8"});
        expect(std::string(fix::find(to_seller[0], 150).value_or("")), std::string("F"));
        expect(std::string(fix::find(to_seller[0], 32).value_or("")), std::string("4"));
    }

    std::println("ouch gateway tests passed");
}
