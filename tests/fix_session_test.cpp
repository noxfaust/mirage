#include "mirage/fix/session.hpp"
#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

namespace
{

auto from_client(std::string type, std::int64_t seq, std::vector<fix::Field> extra = {})
    -> fix::Message
{
    fix::Message m{
        .type = std::move(type),
        .fields = {{49, "CLIENT"}, {56, "MIRAGE"}, {34, std::to_string(seq)}}};
    m.fields.insert(m.fields.end(), extra.begin(), extra.end());
    return m;
}

auto order_message(std::string id) -> fix::Message
{
    return {.type = "8", .fields = {{11, std::move(id)}}};
}

}  // namespace

int main()
{
    using namespace fix;
    constexpr Ns second = 1'000'000'000;
    auto logged_on = [](std::vector<Field> extra = {})
    {
        Session session("MIRAGE", "CLIENT");
        std::vector<Field> fields{{108, "30"}};
        fields.insert(fields.end(), extra.begin(), extra.end());
        session.logon(from_client("A", 1, fields), "FIX.4.4", 0);
        return session;
    };

    {
        Session session("MIRAGE", "CLIENT");
        auto step = session.logon(from_client("A", 1, {{108, "30"}}), "FIX.4.4", 0);
        auto out = decoded(step.bytes);
        expect(msg_types(out), {"A"});
        expect(find(out[0], 49), std::optional<std::string_view>("MIRAGE"));
        expect(find(out[0], 56), std::optional<std::string_view>("CLIENT"));
        expect(find(out[0], 108), std::optional<std::string_view>("30"));
        expect(seq_of(out[0]), std::int64_t{1});
        expect(session.connected(), true);
        expect(session.next_incoming(), MsgSeqNum{2});
        expect(step.bytes.starts_with("8=FIX.4.4"), true);
    }

    {
        Session session("MIRAGE", "CLIENT");
        auto step = session.logon(from_client("A", 1, {{108, "30"}, {1137, "9"}}), "FIXT.1.1", 0);
        auto out = decoded(step.bytes);
        expect(find(out[0], 1137), std::optional<std::string_view>("9"));
        expect(step.bytes.starts_with("8=FIXT.1.1"), true);
    }

    {
        auto session = logged_on();
        auto out = decoded(session.receive(from_client("1", 2, {{112, "ping"}}), second).bytes);
        expect(msg_types(out), {"0"});
        expect(find(out[0], 112), std::optional<std::string_view>("ping"));
    }

    // heartbeat after 30s quiet, TestRequest after 36s silent, disconnect if it goes unanswered
    {
        auto session = logged_on();
        expect(session.on_timer(29 * second).bytes, std::string());
        expect(msg_types(decoded(session.on_timer(30 * second).bytes)), {"0"});
        expect(msg_types(decoded(session.on_timer(36 * second).bytes)), {"1"});
        expect(session.on_timer(50 * second).close, false);
        auto gone = session.on_timer(66 * second);
        expect(gone.close, true);
        expect(msg_types(decoded(gone.bytes)), {"5"});
        expect(session.connected(), false);
    }

    // a gap asks for a resend once; resent messages then arrive in order
    {
        auto session = logged_on();
        auto ask = decoded(session.receive(from_client("D", 5), second).bytes);
        expect(msg_types(ask), {"2"});
        expect(find(ask[0], 7), std::optional<std::string_view>("2"));
        expect(find(ask[0], 16), std::optional<std::string_view>("0"));
        expect(session.receive(from_client("D", 6), second).bytes, std::string());
        expect(
            session.receive(from_client("D", 2, {{43, "Y"}}), second).app.size(), std::size_t{1});
        auto filled =
            session.receive(from_client("4", 3, {{43, "Y"}, {123, "Y"}, {36, "5"}}), second);
        expect(filled.app.size(), std::size_t{0});
        expect(
            session.receive(from_client("D", 5, {{43, "Y"}}), second).app.size(), std::size_t{1});
        expect(
            session.receive(from_client("D", 6, {{43, "Y"}}), second).app.size(), std::size_t{1});
        expect(session.next_incoming(), MsgSeqNum{7});
        // the gap is closed, so a new gap asks again
        expect(msg_types(decoded(session.receive(from_client("D", 9), second).bytes)), {"2"});
    }

    // too low: logout unless it is a possible duplicate
    {
        auto session = logged_on();
        session.receive(from_client("0", 2), second);
        expect(session.receive(from_client("0", 2, {{43, "Y"}}), second).close, false);
        auto step = session.receive(from_client("0", 2), second);
        expect(step.close, true);
        auto out = decoded(step.bytes);
        expect(
            find(out[0], 58),
            std::optional<std::string_view>("MsgSeqNum too low, expecting 3 but received 2"));
    }

    // resend: application messages again with PossDupFlag, admin ones as one gap fill
    {
        auto session = logged_on();
        session.send(order_message("a"), second);
        session.send(order_message("b"), 2 * second);
        session.on_timer(40 * second);  // heartbeat, seq 4
        session.send(order_message("c"), 41 * second);
        auto out =
            decoded(session.receive(from_client("2", 2, {{7, "1"}, {16, "0"}}), 50 * second).bytes);
        expect(msg_types(out), {"4", "8", "8", "4", "8"});
        expect(seq_of(out[0]), std::int64_t{1});
        expect(find(out[0], 36), std::optional<std::string_view>("2"));
        expect(find(out[0], 123), std::optional<std::string_view>("Y"));
        expect(seq_of(out[1]), std::int64_t{2});
        expect(find(out[1], 43), std::optional<std::string_view>("Y"));
        expect(find(out[1], 122), std::optional<std::string_view>(format_time(second)));
        expect(find(out[1], 11), std::optional<std::string_view>("a"));
        expect(seq_of(out[3]), std::int64_t{4});
        expect(seq_of(out[4]), std::int64_t{5});
        auto part =
            decoded(session.receive(from_client("2", 3, {{7, "3"}, {16, "3"}}), 51 * second).bytes);
        expect(msg_types(part), {"8"});
        expect(find(part[0], 11), std::optional<std::string_view>("b"));
    }

    // messages sent while disconnected are stored and recovered after reconnecting
    {
        auto session = logged_on();
        session.disconnected();
        expect(session.send(order_message("fill"), second).bytes, std::string());
        auto back =
            decoded(session.logon(from_client("A", 2, {{108, "30"}}), "FIX.4.4", 2 * second).bytes);
        expect(seq_of(back[0]), std::int64_t{3});
        auto out =
            decoded(session.receive(from_client("2", 3, {{7, "2"}, {16, "0"}}), 3 * second).bytes);
        expect(msg_types(out), {"8", "4"});
        expect(find(out[0], 11), std::optional<std::string_view>("fill"));
    }

    // a logon ahead of the expected sequence number triggers a resend request
    {
        auto session = logged_on();
        session.disconnected();
        auto out =
            decoded(session.logon(from_client("A", 7, {{108, "30"}}), "FIX.4.4", second).bytes);
        expect(msg_types(out), {"A", "2"});
        expect(find(out[1], 7), std::optional<std::string_view>("2"));
    }

    {
        auto session = logged_on();
        session.receive(from_client("0", 2), second);
        session.disconnected();
        auto step = session.logon(from_client("A", 1, {{108, "30"}}), "FIX.4.4", second);
        expect(step.close, true);
        expect(msg_types(decoded(step.bytes)), {"5"});
    }

    {
        auto session = logged_on();
        session.send(order_message("a"), second);
        session.disconnected();
        auto out = decoded(
            session.logon(from_client("A", 1, {{108, "30"}, {141, "Y"}}), "FIX.4.4", second).bytes);
        expect(seq_of(out[0]), std::int64_t{1});
        expect(find(out[0], 141), std::optional<std::string_view>("Y"));
        expect(session.next_incoming(), MsgSeqNum{2});
    }

    // sequence reset in reset mode moves the expected number regardless of MsgSeqNum
    {
        auto session = logged_on();
        session.receive(from_client("4", 99, {{36, "20"}}), second);
        expect(session.next_incoming(), MsgSeqNum{20});
    }

    {
        auto session = logged_on();
        auto step = session.receive(from_client("5", 2), second);
        expect(step.close, true);
        expect(msg_types(decoded(step.bytes)), {"5"});
        expect(session.connected(), false);
    }

    {
        auto session = logged_on();
        session.skip_outgoing(3);
        auto out = decoded(session.send(order_message("a"), second).bytes);
        expect(seq_of(out[0]), std::int64_t{5});
        auto resent =
            decoded(session.receive(from_client("2", 2, {{7, "2"}, {16, "0"}}), second).bytes);
        expect(msg_types(resent), {"4", "8"});
        expect(find(resent[0], 36), std::optional<std::string_view>("5"));
    }

    // fault: held messages get no sequence number until released, so resend cannot leak them
    {
        auto session = logged_on();
        session.hold(true);
        expect(session.send(order_message("a"), second).bytes, std::string());
        expect(session.send(order_message("b"), second).bytes, std::string());
        expect(msg_types(decoded(session.on_timer(31 * second).bytes)), {"0"});
        auto out = decoded(session.release(32 * second).bytes);
        expect(msg_types(out), {"8", "8"});
        expect(seq_of(out[0]), std::int64_t{3});
        expect(seq_of(out[1]), std::int64_t{4});
    }

    {
        Session session("MIRAGE", "CLIENT");
        auto step = session.refuse("FIX.4.4", "logon refused by test", 0);
        expect(step.close, true);
        auto out = decoded(step.bytes);
        expect(find(out[0], 58), std::optional<std::string_view>("logon refused by test"));
    }

    {
        auto session = logged_on();
        auto step = session.receive(from_client("D", 2, {{11, "x"}}), second);
        expect(step.app.size(), std::size_t{1});
        expect(step.app[0].type, std::string("D"));
        expect(session.receive(from_client("0", 3), second).app.size(), std::size_t{0});
    }
    std::println("fix session tests passed");
}
