#pragma once

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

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

// loses, repeats, reorders or holds datagrams on purpose, the same way for the same seed
template <typename Datagram>
class Damage
{
public:
    explicit Damage(std::uint64_t seed = 1) noexcept
        : m_rng_state(seed)
    {
    }

    // returns what actually goes out on the wire
    auto transmit(Datagram datagram) -> std::vector<Datagram>
    {
        if (m_paused)
        {
            m_backlog.push_back(std::move(datagram));
            return {};
        }
        return send(std::move(datagram));
    }

    void set_faults(FeedFaults faults) noexcept
    {
        m_faults = faults;
    }

    void drop_next(int count) noexcept
    {
        m_drop_count = count;
    }

    // datagrams are held until resume, like a stalled feed that then bursts
    void pause() noexcept
    {
        m_paused = true;
    }

    auto resume() -> std::vector<Datagram>
    {
        m_paused = false;
        std::vector<Datagram> out;
        for (auto& datagram : std::exchange(m_backlog, {}))
        {
            auto sent = send(std::move(datagram));
            out.insert(out.end(), sent.begin(), sent.end());
        }
        return out;
    }

private:
    auto send(Datagram datagram) -> std::vector<Datagram>
    {
        std::vector<Datagram> out;
        bool dropped = m_drop_count > 0 ? (--m_drop_count, true) : chance(m_faults.drop);
        if (!dropped)
        {
            if (!m_held && chance(m_faults.reorder))
            {
                m_held = std::move(datagram);
                return out;
            }
            out.push_back(datagram);
            if (chance(m_faults.duplicate))
            {
                out.push_back(std::move(datagram));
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
    auto chance(double probability) noexcept -> bool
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

    std::uint64_t m_rng_state;
    FeedFaults m_faults{};
    int m_drop_count = 0;
    bool m_paused = false;
    std::vector<Datagram> m_backlog{};
    std::optional<Datagram> m_held{};
};

}  // namespace mirage
