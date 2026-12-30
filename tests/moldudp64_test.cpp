#include <string>
#include <vector>

#include "mirage/itch/message.hpp"
#include "mirage/moldudp64/publisher.hpp"
#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

int main()
{
    // one packet: session, first sequence number, count, then length-prefixed messages
    {
        moldudp64::Publisher publisher("FEED1");
        auto packets = publisher.publish({"abc", "de"});
        expect(packets.size(), std::size_t{1});
        const auto& bytes = packets[0];
        expect(bytes.substr(0, 10), std::string("FEED1     "));
        expect(bytes.substr(10, 8), std::string("\0\0\0\0\0\0\0\x01", 8));
        expect(bytes.substr(18, 2), std::string("\0\x02", 2));
        expect(
            bytes.substr(20), std::string(
                                  "\0\x03"
                                  "abc"
                                  "\0\x02"
                                  "de",
                                  9));
        auto packet = moldudp64::decode(bytes);
        expect(packet->messages, std::vector<std::string>{"abc", "de"});
        expect(publisher.next_sequence_number(), std::uint64_t{3});
    }

    // messages are split so no packet goes over the size limit
    {
        // room for three 12 byte messages, each with its 2 byte length
        moldudp64::Publisher publisher("FEED1", 20 + 3 * 14);
        std::vector<std::string> messages;
        for (int i = 0; i < 5; ++i)
        {
            messages.push_back(encode(itch::SystemEvent{}));
        }
        auto packets = publisher.publish(messages);
        expect(packets.size(), std::size_t{2});
        expect(moldudp64::decode(packets[0])->count, std::uint16_t{3});
        expect(moldudp64::decode(packets[1])->sequence_number, std::uint64_t{4});
        expect(moldudp64::decode(packets[1])->count, std::uint16_t{2});
        expect(moldudp64::decode(packets[0])->messages[0], encode(itch::SystemEvent{}));
    }

    // heartbeats and end of session carry the next sequence number and no messages
    {
        moldudp64::Publisher publisher("FEED1");
        publisher.publish({"a"});
        auto heartbeat = moldudp64::decode(publisher.heartbeat());
        expect(heartbeat->sequence_number, std::uint64_t{2});
        expect(heartbeat->count, std::uint16_t{0});
        expect(moldudp64::decode(publisher.end_of_session())->count, moldudp64::END_OF_SESSION);
    }

    // a lost message can be asked for again, but not one that was never sent
    {
        moldudp64::Publisher publisher("FEED1");
        publisher.publish({"a", "b", "c"});
        auto request = [](std::string session, std::uint64_t seq, std::uint16_t count)
        {
            return encode(
                moldudp64::Request{
                    .session = alpha<10>(session), .sequence_number = seq, .count = count});
        };
        auto answer = moldudp64::decode(*publisher.answer(request("FEED1", 2, 5)));
        expect(answer->sequence_number, std::uint64_t{2});
        expect(answer->messages, std::vector<std::string>{"b", "c"});
        expect(publisher.answer(request("FEED1", 4, 1)).has_value(), false);
        expect(publisher.answer(request("FEED1", 0, 1)).has_value(), false);
        expect(publisher.answer(request("OTHER", 1, 1)).has_value(), false);
        expect(publisher.answer("short").has_value(), false);
    }

    // broken packets are rejected, not read past the end
    {
        moldudp64::Publisher publisher("FEED1");
        auto bytes = publisher.publish({"abc"})[0];
        expect(moldudp64::decode(bytes.substr(0, bytes.size() - 1)).has_value(), false);
        expect(moldudp64::decode(bytes + "x").has_value(), false);
        expect(moldudp64::decode(bytes.substr(0, 19)).has_value(), false);
    }

    std::println("moldudp64 tests passed");
}
