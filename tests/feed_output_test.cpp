#include "mirage/feed_output.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "mirage/itch/encoder.hpp"
#include "mirage/itch/message.hpp"
#include "mirage/moldudp64/publisher.hpp"
#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

namespace
{

constexpr Ns second = 1'000'000'000;

auto instruments() -> std::vector<Instrument>
{
    return {{.id = 7, .symbol = "ACME", .price_decimals = 2, .lot_size = 10}};
}

auto output() -> FeedOutput<itch::Encoder, moldudp64::Publisher>
{
    return {itch::Encoder(instruments(), 0), moldudp64::Publisher("FEED1")};
}

auto added(OrderId id) -> std::vector<Packet>
{
    return {{
        .seq = id,
        .updates = {{.type = MdType::ADD, .instrument = 7, .order_id = id, .price = 100, .qty = 1}},
    }};
}

auto request(std::string_view session, std::uint64_t sequence) -> std::string
{
    return moldudp64::encode(
        moldudp64::Request{
            .session = alpha<10>(session),
            .sequence_number = sequence,
            .count = 1,
        });
}

auto packet(const std::string& datagram) -> moldudp64::Packet
{
    auto decoded = moldudp64::decode(datagram);
    expect(decoded.has_value(), true);
    return *decoded;
}

}  // namespace

int main()
{
    // the opening messages go out as one packet
    {
        auto feed = output();
        auto start = feed.start(0);
        expect(start.size(), std::size_t{1});
        auto opening = packet(start[0]);
        expect(trimmed(opening.session), std::string_view("FEED1"));
        expect(opening.sequence_number, std::uint64_t{1});
        expect(opening.count, std::uint16_t{3});
    }

    // a dropped datagram leaves a gap that a resend request fills
    {
        auto feed = output();
        feed.start(0);
        feed.damage().drop_next(1);
        expect(feed.publish(added(1), 0).empty(), true);
        auto second_add = feed.publish(added(2), 0);
        auto third_add = feed.publish(added(3), 0);
        expect(packet(second_add.at(0)).sequence_number, std::uint64_t{5});
        expect(packet(third_add.at(0)).sequence_number, std::uint64_t{6});

        auto resent = feed.answer(request("FEED1", 4));
        expect(resent.has_value(), true);
        auto gap = packet(*resent);
        expect(gap.sequence_number, std::uint64_t{4});
        expect(gap.messages.size(), std::size_t{1});
        expect(
            std::get<itch::AddOrder>(*itch::decode(gap.messages[0])).order_reference_number,
            std::uint64_t{1});

        expect(feed.answer("junk").has_value(), false);
        expect(feed.answer("").has_value(), false);
        expect(feed.answer(request("FEED1", 50)).has_value(), false);
        expect(feed.answer(request("OTHER", 4)).has_value(), false);
    }

    // a quiet feed heartbeats once a second, unless it is paused
    {
        auto feed = output();
        feed.start(0);
        expect(feed.on_timer(second / 2).empty(), true);
        auto beat = feed.on_timer(2 * second);
        expect(beat.size(), std::size_t{1});
        expect(packet(beat[0]).count, std::uint16_t{0});
        expect(packet(beat[0]).sequence_number, std::uint64_t{4});

        feed.damage().pause();
        expect(feed.on_timer(10 * second).empty(), true);
        auto held = feed.damage().resume();
        expect(held.size(), std::size_t{1});
        expect(packet(held[0]).count, std::uint16_t{0});
    }

    // the session ends with a count of 0xFFFF
    {
        auto feed = output();
        expect(packet(feed.end_of_session()).count, moldudp64::END_OF_SESSION);
    }

    std::println("feed output tests passed");
}
