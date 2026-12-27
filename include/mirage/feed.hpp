#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "mirage/engine.hpp"

namespace mirage
{

// chance per packet, 0 to 1
struct FeedFaults
{
    double drop = 0;
    double duplicate = 0;
    // the packet is held back and sent after the next one
    double reorder = 0;
};

using SeqNum = std::uint64_t;

struct Packet
{
    SeqNum seq = 0;
    Ns time = 0;
    std::vector<MdUpdate> updates{};
};

// venue-agnostic market data channel: sequences engine updates and damages them on purpose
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
    auto transmit(Packet packet) -> std::vector<Packet>;
    auto chance(double probability) noexcept -> bool;

    std::uint64_t m_rng_state;
    SeqNum m_seq = 0;
    FeedFaults m_faults{};
    int m_drop_count = 0;
    bool m_paused = false;
    std::vector<Packet> m_backlog{};
    std::optional<Packet> m_held{};
};

}  // namespace mirage
