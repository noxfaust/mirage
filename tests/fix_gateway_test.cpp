#include "mirage/fix/gateway.hpp"
#include "mirage/router.hpp"
#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

namespace
{

struct FixClient
{
    fix::Gateway* gateway = nullptr;
    ConnectionId connection = 1;
    std::string comp_id = "CLIENT";
    std::string begin_string = "FIX.4.4";
    std::int64_t seq = 1;
    bool closed = false;

    auto send(std::string type, std::vector<fix::Field> fields, Ns now = 0) -> Actions
    {
        fix::Message m{
            .type = std::move(type),
            .fields =
                {{49, comp_id},
                 {56, "MIRAGE"},
                 {34, std::to_string(seq++)},
                 {52, fix::format_time(now)}},
        };
        m.fields.insert(m.fields.end(), fields.begin(), fields.end());
        return gateway->on_bytes(connection, fix::encode(begin_string, m), now);
    }

    auto take(const Actions& actions) -> std::vector<fix::Message>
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
        return decoded(bytes);
    }

    auto ask(std::string type, std::vector<fix::Field> fields, Ns now = 0)
        -> std::vector<fix::Message>
    {
        return take(send(std::move(type), std::move(fields), now));
    }

    auto logon(Ns now = 0) -> std::vector<fix::Message>
    {
        return ask("A", {{98, "0"}, {108, "30"}}, now);
    }

    auto order(
        std::string id, std::string side, std::string price, std::string qty, std::string tif = "0")
        -> Actions
    {
        return send(
            "D",
            {{11, id}, {55, "ACME"}, {54, side}, {38, qty}, {40, "2"}, {44, price}, {59, tif}});
    }
};

auto tag(const fix::Message& m, int t) -> std::string
{
    return std::string(fix::find(m, t).value_or("<missing>"));
}

}  // namespace

int main()
{
    using namespace fix;
    std::vector<Instrument> instruments{{.id = 1, .symbol = "ACME", .price_decimals = 2}};
    auto exchange = [&]
    {
        return Exchange{.engine = Engine(instruments)};
    };

    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .comp_id = "ALICE"};
        expect(msg_types(alice.logon()), {"A"});
        auto out = alice.take(alice.order("a1", "1", "125.00", "10"));
        expect(msg_types(out), {"8"});
        expect(tag(out[0], 11), std::string("a1"));
        expect(tag(out[0], 150), std::string("0"));
        expect(tag(out[0], 39), std::string("0"));
        expect(tag(out[0], 55), std::string("ACME"));
        expect(tag(out[0], 54), std::string("1"));
        expect(tag(out[0], 38), std::string("10"));
        expect(tag(out[0], 44), std::string("125.00"));
        expect(tag(out[0], 151), std::string("10"));
        expect(tag(out[0], 14), std::string("0"));
        expect(tag(out[0], 20), std::string("<missing>"));
        expect(ex.engine.best(1, Side::BUY), std::optional<Price>(12500));
    }

    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .connection = 1, .comp_id = "ALICE"};
        FixClient bob{.gateway = &gateway, .connection = 2, .comp_id = "BOB"};
        alice.logon();
        bob.logon();
        alice.order("a1", "2", "125.05", "10");
        auto actions = bob.order("b1", "1", "125.10", "4");
        auto to_bob = bob.take(actions);
        auto to_alice = alice.take(actions);
        expect(msg_types(to_bob), {"8", "8"});
        expect(tag(to_bob[1], 150), std::string("F"));
        expect(tag(to_bob[1], 39), std::string("2"));
        expect(tag(to_bob[1], 31), std::string("125.05"));
        expect(tag(to_bob[1], 32), std::string("4"));
        expect(tag(to_bob[1], 6), std::string("125.050000"));
        expect(msg_types(to_alice), {"8"});
        expect(tag(to_alice[0], 11), std::string("a1"));
        expect(tag(to_alice[0], 39), std::string("1"));
        expect(tag(to_alice[0], 151), std::string("6"));
        expect(gateway.trader_of("ALICE") != gateway.trader_of("BOB"), true);
    }

    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient old{
            .gateway = &gateway, .connection = 1, .comp_id = "OLD", .begin_string = "FIX.4.2"};
        FixClient bob{.gateway = &gateway, .connection = 2, .comp_id = "BOB"};
        old.logon();
        bob.logon();
        bob.order("b1", "2", "125.00", "3");
        auto out = old.take(old.order("o1", "1", "125.00", "5"));
        expect(msg_types(out), {"8", "8"});
        expect(tag(out[0], 20), std::string("0"));
        expect(tag(out[1], 150), std::string("1"));
        expect(tag(out[1], 39), std::string("1"));
        expect(out.size() > 0 && decoded(fix::encode("FIX.4.2", out[1])).size() == 1, true);
    }

    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient modern{.gateway = &gateway, .comp_id = "NEW", .begin_string = "FIXT.1.1"};
        auto out = modern.ask("A", {{98, "0"}, {108, "30"}, {1137, "9"}});
        expect(tag(out[0], 1137), std::string("9"));
        expect(msg_types(modern.take(modern.order("n1", "1", "1.00", "1"))), {"8"});
    }

    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .comp_id = "ALICE"};
        alice.logon();
        alice.order("a1", "1", "125.00", "10");
        auto replaced = alice.ask(
            "G", {{11, "a2"},
                  {41, "a1"},
                  {55, "ACME"},
                  {54, "1"},
                  {38, "6"},
                  {40, "2"},
                  {44, "125.00"}});
        expect(tag(replaced[0], 150), std::string("5"));
        expect(tag(replaced[0], 11), std::string("a2"));
        expect(tag(replaced[0], 41), std::string("a1"));
        expect(tag(replaced[0], 38), std::string("6"));
        auto stale = alice.ask("F", {{11, "a3"}, {41, "a1"}, {55, "ACME"}, {54, "1"}});
        expect(msg_types(stale), {"9"});
        expect(tag(stale[0], 102), std::string("1"));
        expect(tag(stale[0], 434), std::string("1"));
        expect(tag(stale[0], 41), std::string("a1"));
        auto cancelled = alice.ask("F", {{11, "a4"}, {41, "a2"}, {55, "ACME"}, {54, "1"}});
        expect(tag(cancelled[0], 150), std::string("4"));
        expect(tag(cancelled[0], 39), std::string("4"));
        expect(tag(cancelled[0], 11), std::string("a4"));
        expect(tag(cancelled[0], 41), std::string("a2"));
        expect(ex.engine.orders(1).empty(), true);
        auto unknown = alice.ask(
            "G",
            {{11, "a5"}, {41, "zz"}, {55, "ACME"}, {54, "1"}, {38, "1"}, {40, "2"}, {44, "1.00"}});
        expect(tag(unknown[0], 434), std::string("2"));
    }

    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .comp_id = "ALICE"};
        alice.logon();
        auto unknown = alice.ask(
            "D", {{11, "x1"}, {55, "NOPE"}, {54, "1"}, {38, "1"}, {40, "2"}, {44, "1.00"}});
        expect(tag(unknown[0], 150), std::string("8"));
        expect(tag(unknown[0], 103), std::string("1"));
        expect(tag(unknown[0], 55), std::string("NOPE"));
        auto precise = alice.take(alice.order("x2", "1", "1.001", "1"));
        expect(tag(precise[0], 58), std::string("Price missing or with more than 2 decimals"));
        auto stop = alice.ask("D", {{11, "x3"}, {55, "ACME"}, {54, "1"}, {38, "1"}, {40, "3"}});
        expect(tag(stop[0], 150), std::string("8"));
        Router router(ex, gateway);
        router.control(backdoor::SetStatus{.instrument = 1, .status = TradingStatus::HALTED}, 0);
        auto halted = alice.take(alice.order("x4", "1", "1.00", "1"));
        expect(tag(halted[0], 103), std::string("2"));
        expect(tag(halted[0], 58), std::string("market closed or halted"));
        auto odd = alice.ask("R", {{131, "q"}});
        expect(msg_types(odd), {"j"});
        expect(tag(odd[0], 372), std::string("R"));
    }

    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .comp_id = "ALICE"};
        alice.logon();
        alice.order("a1", "2", "1.00", "1");
        expect(
            tag(alice.take(alice.order("a1", "2", "1.01", "1"))[0], 58),
            std::string("duplicate ClOrdID"));
        auto post = alice.ask(
            "D",
            {{11, "p1"}, {55, "ACME"}, {54, "1"}, {38, "1"}, {40, "2"}, {44, "1.00"}, {18, "6"}});
        expect(tag(post[0], 150), std::string("8"));
    }

    // unsolicited cancels keep the order's own ClOrdID
    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .comp_id = "ALICE"};
        alice.logon();
        auto ioc = alice.take(alice.order("i1", "1", "1.00", "5", "3"));
        expect(msg_types(ioc), {"8", "8"});
        expect(tag(ioc[1], 150), std::string("4"));
        expect(tag(ioc[1], 11), std::string("i1"));
        expect(tag(ioc[1], 41), std::string("<missing>"));
        alice.order("d1", "1", "1.00", "5");
        Router router(ex, gateway);
        router.control(backdoor::SetStatus{.instrument = 1, .status = TradingStatus::CLOSED}, 1);
        auto close = alice.take(gateway.take());
        expect(tag(close[0], 150), std::string("C"));
        expect(tag(close[0], 39), std::string("C"));
    }

    // nobody is told about injected orders
    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .comp_id = "ALICE"};
        alice.logon();
        Router router(ex, gateway);
        router.control(
            backdoor::InjectOrder{
                .order =
                    {.trader = 9, .instrument = 1, .side = Side::SELL, .price = 100, .qty = 5}},
            0);
        expect(gateway.take().sends.size(), std::size_t{0});
        auto fill = alice.take(alice.order("a1", "1", "1.00", "5"));
        expect(tag(fill[1], 39), std::string("2"));
    }

    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient stranger{.gateway = &gateway, .connection = 1};
        fix::Message wrong{
            .type = "A", .fields = {{49, "X"}, {56, "SOMEONE"}, {34, "1"}, {108, "30"}}};
        auto actions = gateway.on_bytes(1, fix::encode("FIX.4.4", wrong), 0);
        expect(stranger.take(actions).size(), std::size_t{0});
        expect(stranger.closed, true);
        FixClient rude{.gateway = &gateway, .connection = 2, .comp_id = "RUDE"};
        rude.take(rude.order("r1", "1", "1.00", "1"));
        expect(rude.closed, true);
        FixClient alice{.gateway = &gateway, .connection = 3, .comp_id = "ALICE"};
        FixClient twin{.gateway = &gateway, .connection = 4, .comp_id = "ALICE"};
        alice.logon();
        twin.logon();
        expect(twin.closed, true);
        expect(alice.closed, false);
    }

    // fault: a dropped connection misses a fill, then recovers it with a resend request
    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        FixClient alice{.gateway = &gateway, .connection = 1, .comp_id = "ALICE"};
        FixClient bob{.gateway = &gateway, .connection = 2, .comp_id = "BOB"};
        alice.logon();
        bob.logon();
        alice.order("a1", "2", "1.00", "5");
        alice.take(gateway.apply(fault::Disconnect{.comp_id = "ALICE"}, 1));
        expect(alice.closed, true);
        auto missed = bob.order("b1", "1", "1.00", "5");
        expect(alice.take(missed).size(), std::size_t{0});
        FixClient again{.gateway = &gateway, .connection = 3, .comp_id = "ALICE", .seq = alice.seq};
        auto back = again.logon(2);
        expect(seq_of(back[0]), std::int64_t{4});
        auto recovered = again.ask("2", {{7, "3"}, {16, "0"}}, 3);
        expect(msg_types(recovered), {"8", "4"});
        expect(tag(recovered[0], 43), std::string("Y"));
        expect(tag(recovered[0], 39), std::string("2"));
    }

    {
        auto ex = exchange();
        Gateway gateway(ex, instruments, {});
        gateway.apply(fault::RefuseLogons{.comp_id = "ALICE"}, 0);
        FixClient refused{.gateway = &gateway, .connection = 1, .comp_id = "ALICE"};
        auto out = refused.logon();
        expect(msg_types(out), {"5"});
        expect(tag(out[0], 58), std::string("logon refused"));
        expect(refused.closed, true);

        FixClient alice{.gateway = &gateway, .connection = 2, .comp_id = "ALICE", .seq = 1};
        expect(msg_types(alice.logon()), {"A"});
        alice.take(gateway.apply(fault::HoldAcks{.comp_id = "ALICE"}, 0));
        expect(alice.take(alice.order("a1", "1", "1.00", "1")).size(), std::size_t{0});
        auto released = alice.take(gateway.apply(fault::ReleaseAcks{.comp_id = "ALICE"}, 1));
        expect(msg_types(released), {"8"});
        expect(tag(released[0], 11), std::string("a1"));

        gateway.apply(fault::SkipSeq{.comp_id = "ALICE", .count = 5}, 1);
        auto before = seq_of(released[0]);
        auto skipped = alice.take(alice.order("a2", "1", "1.00", "1"));
        expect(seq_of(skipped[0]), before + 6);
    }

    {
        std::vector<Instrument> scheduled{{
            .id = 1,
            .symbol = "ACME",
            .price_decimals = 2,
            .schedule = {{.at = 100, .status = TradingStatus::CLOSED}},
        }};
        auto ex = Exchange{.engine = Engine(scheduled)};
        Gateway gateway(ex, scheduled, {});
        Router router(ex, gateway);
        FixClient alice{.gateway = &gateway, .comp_id = "ALICE"};
        alice.logon();
        alice.order("a1", "1", "1.00", "1");
        router.advance(100);
        auto out = alice.take(gateway.take());
        expect(msg_types(out), {"8"});
        expect(tag(out[0], 150), std::string("C"));
    }
    // a trade between two gateways reaches both sides through the router
    {
        auto ex = exchange();
        Gateway first(ex, instruments, {});
        Gateway second(ex, instruments, {.first_trader = 0x9000'0000});
        Router router(ex, first, second);
        FixClient alice{.gateway = &first, .comp_id = "ALICE"};
        FixClient bob{.gateway = &second, .comp_id = "BOB"};
        alice.logon();
        bob.logon();
        alice.order("a1", "2", "1.00", "5");
        auto actions = bob.order("b1", "1", "1.00", "5");
        expect(msg_types(bob.take(actions)), {"8", "8"});
        expect(actions.execs.size(), std::size_t{1});
        expect(router.route(actions, 0).size(), std::size_t{1});
        expect(actions.execs.empty(), true);
        auto fill = alice.take(first.take());
        expect(msg_types(fill), {"8"});
        expect(tag(fill[0], 11), std::string("a1"));
        expect(tag(fill[0], 39), std::string("2"));
    }
    // a venue's own codes: sell short comes in as 5, trades as a sell and goes back as 2
    {
        auto ex = exchange();
        auto codes = fix::standard_codes();
        codes.side.codes.push_back({"5", Side::SELL});
        codes.reject_reason.codes = {{"18", RejectReason::UNKNOWN_INSTRUMENT}};
        Gateway gateway(ex, instruments, {.codes = codes});
        FixClient alice{.gateway = &gateway, .comp_id = "ALICE"};
        alice.logon();
        auto out = alice.take(alice.order("a1", "5", "125.00", "10"));
        expect(tag(out[0], 150), std::string("0"));
        expect(tag(out[0], 54), std::string("2"));
        expect(ex.engine.best(1, Side::SELL), std::optional<Price>(12500));
        auto bad = alice.take(alice.order("a2", "7", "125.00", "10"));
        expect(tag(bad[0], 150), std::string("8"));
        expect(tag(bad[0], 58), std::string("unknown Side"));
        auto unknown = alice.ask(
            "D", {{11, "a3"}, {55, "NOPE"}, {54, "1"}, {38, "1"}, {40, "2"}, {44, "1.00"}});
        expect(tag(unknown[0], 103), std::string("18"));
    }
    std::println("fix gateway tests passed");
}
