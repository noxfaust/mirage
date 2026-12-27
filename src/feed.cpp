#include "mirage/feed.hpp"

#include <utility>

namespace mirage
{

Feed::Feed(std::uint64_t seed) noexcept
    : m_rng_state(seed)
{
}

auto Feed::publish(std::vector<MdUpdate> updates, Ns now) -> std::vector<Packet>
{
    if (updates.empty())
    {
        return {};
    }
    // sequenced before any fault, so a lost packet shows up as a gap like on a real feed
    Packet packet{.seq = ++m_seq, .time = now, .updates = std::move(updates)};
    if (m_paused)
    {
        m_backlog.push_back(std::move(packet));
        return {};
    }
    return transmit(std::move(packet));
}

void Feed::set_faults(FeedFaults faults) noexcept
{
    m_faults = faults;
}

void Feed::drop_next(int count) noexcept
{
    m_drop_count = count;
}

void Feed::pause() noexcept
{
    m_paused = true;
}

auto Feed::resume() -> std::vector<Packet>
{
    m_paused = false;
    std::vector<Packet> out;
    for (auto& packet : std::exchange(m_backlog, {}))
    {
        auto sent = transmit(std::move(packet));
        out.insert(out.end(), sent.begin(), sent.end());
    }
    return out;
}

auto Feed::last_seq() const noexcept -> SeqNum
{
    return m_seq;
}

auto Feed::transmit(Packet packet) -> std::vector<Packet>
{
    std::vector<Packet> out;
    bool dropped = m_drop_count > 0 ? (--m_drop_count, true) : chance(m_faults.drop);
    if (!dropped)
    {
        if (!m_held && chance(m_faults.reorder))
        {
            m_held = std::move(packet);
            return out;
        }
        out.push_back(packet);
        if (chance(m_faults.duplicate))
        {
            out.push_back(std::move(packet));
        }
    }
    if (m_held)
    {
        out.push_back(std::move(*m_held));
        m_held.reset();
    }
    return out;
}

// splitmix64: tiny and identical on every platform, unlike std distributions
auto Feed::chance(double probability) noexcept -> bool
{
    if (probability <= 0)
    {
        return false;
    }
    std::uint64_t z = (m_rng_state += 0x9e3779b97f4a7c15);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9;
    z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
    z ^= z >> 31;
    return static_cast<double>(z >> 11) * 0x1p-53 < probability;
}

}  // namespace mirage
