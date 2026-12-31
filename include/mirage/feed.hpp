#pragma once

#include <cstdint>
#include <vector>

#include "mirage/damage.hpp"
#include "mirage/engine.hpp"

namespace mirage
{

using SeqNum = std::uint64_t;

struct Packet
{
    SeqNum seq = 0;
    Ns time = 0;
    std::vector<MdUpdate> updates{};
};

// sequences engine updates and damages them on purpose
class Feed
{
public:
    explicit Feed(std::uint64_t seed = 1) noexcept;

    // one packet per call; returns what actually goes out on the wire
    auto publish(std::vector<MdUpdate> updates, Ns now) -> std::vector<Packet>;

    void set_faults(FeedFaults faults) noexcept;
    void drop_next(int count) noexcept;
    // packets are sequenced but held until resume, like a stalled feed that then bursts
    void pause() noexcept;
    auto resume() -> std::vector<Packet>;

    auto last_seq() const noexcept -> SeqNum;

private:
    SeqNum m_seq = 0;
    Damage<Packet> m_damage;
};

}  // namespace mirage
