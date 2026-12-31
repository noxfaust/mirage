#include "mirage/feed.hpp"

#include <utility>

namespace mirage
{

Feed::Feed(std::uint64_t seed) noexcept
    : m_damage(seed)
{
}

auto Feed::publish(std::vector<MdUpdate> updates, Ns now) -> std::vector<Packet>
{
    if (updates.empty())
    {
        return {};
    }
    // sequenced before any fault, so a lost packet shows up as a gap like on a real feed
    return m_damage.transmit({.seq = ++m_seq, .time = now, .updates = std::move(updates)});
}

void Feed::set_faults(FeedFaults faults) noexcept
{
    m_damage.set_faults(faults);
}

void Feed::drop_next(int count) noexcept
{
    m_damage.drop_next(count);
}

void Feed::pause() noexcept
{
    m_damage.pause();
}

auto Feed::resume() -> std::vector<Packet>
{
    return m_damage.resume();
}

auto Feed::last_seq() const noexcept -> SeqNum
{
    return m_seq;
}

}  // namespace mirage
