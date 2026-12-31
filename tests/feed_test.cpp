#include "mirage/feed.hpp"

#include <cstdint>
#include <string>

#include "mirage/damage.hpp"
#include "support.hpp"

using namespace mirage;
using namespace mirage::test;

namespace
{

auto seqs(const std::vector<Packet>& packets) -> std::vector<SeqNum>
{
    std::vector<SeqNum> result;
    for (const auto& p : packets)
    {
        result.push_back(p.seq);
    }
    return result;
}

auto one_update() -> std::vector<MdUpdate>
{
    return {MdUpdate{.type = MdType::ADD, .instrument = ES}};
}

}  // namespace

int main()
{
    {
        Feed feed;
        expect(seqs(feed.publish(one_update(), 0)), {1});
        expect(seqs(feed.publish({}, 0)), {});
        expect(seqs(feed.publish(one_update(), 0)), {2});
    }

    // dropped packets still consume a sequence number, so the receiver sees a gap
    {
        Feed feed;
        feed.drop_next(2);
        expect(seqs(feed.publish(one_update(), 0)), {});
        expect(seqs(feed.publish(one_update(), 0)), {});
        expect(seqs(feed.publish(one_update(), 0)), {3});
    }

    // with certain reorder every other packet is held back behind its successor
    {
        Feed feed;
        feed.set_faults({.reorder = 1});
        expect(seqs(feed.publish(one_update(), 0)), {});
        expect(seqs(feed.publish(one_update(), 0)), {2, 1});
        expect(seqs(feed.publish(one_update(), 0)), {});
        expect(seqs(feed.publish(one_update(), 0)), {4, 3});
    }

    {
        Feed feed;
        feed.set_faults({.duplicate = 1});
        expect(seqs(feed.publish(one_update(), 0)), {1, 1});
    }

    {
        Feed feed;
        feed.pause();
        expect(seqs(feed.publish(one_update(), 0)), {});
        expect(seqs(feed.publish(one_update(), 0)), {});
        expect(seqs(feed.resume()), {1, 2});
        expect(seqs(feed.publish(one_update(), 0)), {3});
    }

    {
        auto run = [](std::uint64_t seed)
        {
            Feed feed(seed);
            feed.set_faults({.drop = 0.2, .duplicate = 0.2, .reorder = 0.2});
            std::vector<SeqNum> all;
            for (int i = 0; i < 200; ++i)
            {
                auto sent = seqs(feed.publish(one_update(), i));
                all.insert(all.end(), sent.begin(), sent.end());
            }
            return all;
        };
        expect(run(7), run(7));
        expect(run(7) != run(8), true);
    }
    // damage works on any datagram, e.g. framed bytes
    {
        Damage<std::string> damage;
        damage.drop_next(1);
        expect(damage.transmit("a"), std::vector<std::string>{});
        expect(damage.transmit("b"), std::vector<std::string>{"b"});
        damage.pause();
        expect(damage.transmit("c"), std::vector<std::string>{});
        expect(damage.transmit("d"), std::vector<std::string>{});
        expect(damage.resume(), std::vector<std::string>{"c", "d"});
    }
    std::println("feed tests passed");
}
