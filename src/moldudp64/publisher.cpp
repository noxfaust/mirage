#include "mirage/moldudp64/publisher.hpp"

#include <algorithm>
#include <iterator>
#include <utility>

namespace mirage::moldudp64
{

auto encode(const Packet& packet) -> std::string
{
    std::string bytes(packet.session.data(), packet.session.size());
    detail::put_uint(bytes, packet.sequence_number, 8);
    detail::put_uint(bytes, packet.count, 2);
    for (const auto& message : packet.messages)
    {
        detail::put_uint(bytes, message.size(), 2);
        bytes += message;
    }
    return bytes;
}

auto decode(std::string_view bytes) -> std::optional<Packet>
{
    if (bytes.size() < HEADER_SIZE)
    {
        return std::nullopt;
    }
    Packet packet;
    std::ranges::copy(bytes.substr(0, 10), packet.session.begin());
    bytes.remove_prefix(10);
    packet.sequence_number = detail::get_uint(bytes, 8);
    packet.count = static_cast<std::uint16_t>(detail::get_uint(bytes, 2));
    std::size_t blocks = packet.count == END_OF_SESSION ? 0 : packet.count;
    for (std::size_t i = 0; i < blocks; ++i)
    {
        if (bytes.size() < 2)
        {
            return std::nullopt;
        }
        auto length = detail::get_uint(bytes, 2);
        if (bytes.size() < length)
        {
            return std::nullopt;
        }
        packet.messages.emplace_back(bytes.substr(0, length));
        bytes.remove_prefix(length);
    }
    if (!bytes.empty())
    {
        return std::nullopt;
    }
    return packet;
}

auto encode(const Request& request) -> std::string
{
    std::string bytes(request.session.data(), request.session.size());
    detail::put_uint(bytes, request.sequence_number, 8);
    detail::put_uint(bytes, request.count, 2);
    return bytes;
}

auto decode_request(std::string_view bytes) -> std::optional<Request>
{
    if (bytes.size() != HEADER_SIZE)
    {
        return std::nullopt;
    }
    Request request;
    std::ranges::copy(bytes.substr(0, 10), request.session.begin());
    bytes.remove_prefix(10);
    request.sequence_number = detail::get_uint(bytes, 8);
    request.count = static_cast<std::uint16_t>(detail::get_uint(bytes, 2));
    return request;
}

Publisher::Publisher(std::string session, std::size_t max_packet_size)
    : m_session(alpha<10>(session)),
      m_max_packet_size(max_packet_size)
{
}

auto Publisher::publish(std::vector<std::string> messages) -> std::vector<std::string>
{
    auto first = m_sent.size();
    std::ranges::move(messages, std::back_inserter(m_sent));
    std::vector<std::string> packets;
    while (first < m_sent.size())
    {
        auto packet = pack(first, m_sent.size() - first);
        first += packet.count;
        packets.push_back(encode(packet));
    }
    return packets;
}

auto Publisher::heartbeat() const -> std::string
{
    return encode(Packet{.session = m_session, .sequence_number = next_sequence_number()});
}

auto Publisher::end_of_session() const -> std::string
{
    return encode(
        Packet{
            .session = m_session,
            .sequence_number = next_sequence_number(),
            .count = END_OF_SESSION,
        });
}

auto Publisher::answer(std::string_view bytes) const -> std::optional<std::string>
{
    auto request = decode_request(bytes);
    if (!request || request->session != m_session || request->sequence_number == 0 ||
        request->sequence_number >= next_sequence_number() || request->count == 0)
    {
        return std::nullopt;
    }
    return encode(pack(request->sequence_number - 1, request->count));
}

auto Publisher::next_sequence_number() const noexcept -> std::uint64_t
{
    return m_sent.size() + 1;
}

auto Publisher::pack(std::size_t first, std::size_t limit) const -> Packet
{
    Packet packet{.session = m_session, .sequence_number = first + 1};
    auto size = HEADER_SIZE;
    // 0xFFFF in the count field means end of session
    limit = std::min<std::size_t>(limit, END_OF_SESSION - 1);
    for (auto i = first; i < m_sent.size() && packet.messages.size() < limit; ++i)
    {
        auto block = 2 + m_sent[i].size();
        // a message too big for any packet still goes out, alone
        if (!packet.messages.empty() && size + block > m_max_packet_size)
        {
            break;
        }
        size += block;
        packet.messages.push_back(m_sent[i]);
    }
    packet.count = static_cast<std::uint16_t>(packet.messages.size());
    return packet;
}

}  // namespace mirage::moldudp64
