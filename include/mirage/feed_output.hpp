#pragma once

#include <concepts>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "mirage/damage.hpp"
#include "mirage/feed.hpp"

namespace mirage
{

// turns numbered engine packets into message bodies, e.g. ITCH
template <typename C>
concept feed_codec = requires(C codec, const C& view, const Packet& packet) {
    { view.start() } -> std::same_as<std::vector<std::string>>;
    { codec.encode(packet) } -> std::same_as<std::vector<std::string>>;
};

// numbers message bodies into datagrams and keeps them for resend requests, e.g. MoldUDP64
template <typename F>
concept feed_framing = requires(
    F framing, const F& view, std::vector<std::string> messages, std::string_view request) {
    { framing.publish(messages) } -> std::same_as<std::vector<std::string>>;
    { view.heartbeat() } -> std::same_as<std::string>;
    { view.end_of_session() } -> std::same_as<std::string>;
    { view.answer(request) } -> std::same_as<std::optional<std::string>>;
};

// engine packets to wire datagrams: codec, then framing, then damage, so a lost datagram leaves a
// gap in the framing's numbers; knows nothing about sockets
template <feed_codec Codec, feed_framing Framing>
class FeedOutput
{
public:
    FeedOutput(Codec codec, Framing framing, std::uint64_t seed = 1)
        : m_codec(std::move(codec)),
          m_framing(std::move(framing)),
          m_damage(seed)
    {
    }

    auto start(Ns now) -> std::vector<std::string>
    {
        return send(m_framing.publish(m_codec.start()), now);
    }

    auto publish(const std::vector<Packet>& packets, Ns now) -> std::vector<std::string>
    {
        std::vector<std::string> out;
        for (const auto& packet : packets)
        {
            auto sent = send(m_framing.publish(m_codec.encode(packet)), now);
            out.insert(out.end(), sent.begin(), sent.end());
        }
        return out;
    }

    // a heartbeat once nothing has gone out for a second
    auto on_timer(Ns now) -> std::vector<std::string>
    {
        if (now - m_last_sent < 1'000'000'000)
        {
            return {};
        }
        return send({m_framing.heartbeat()}, now);
    }

    // resend replies skip damage
    auto answer(std::string_view request) const -> std::optional<std::string>
    {
        return m_framing.answer(request);
    }

    auto end_of_session() const -> std::string
    {
        return m_framing.end_of_session();
    }

    auto damage() -> Damage<std::string>&
    {
        return m_damage;
    }

private:
    auto send(std::vector<std::string> datagrams, Ns now) -> std::vector<std::string>
    {
        std::vector<std::string> out;
        for (auto& datagram : datagrams)
        {
            auto sent = m_damage.transmit(std::move(datagram));
            out.insert(out.end(), sent.begin(), sent.end());
        }
        m_last_sent = now;
        return out;
    }

    Codec m_codec;
    Framing m_framing;
    Damage<std::string> m_damage;
    Ns m_last_sent = 0;
};

}  // namespace mirage
