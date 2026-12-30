#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mirage/fixed_layout.hpp"

// NASDAQ MoldUDP64 1.0: messages go out in numbered UDP packets, and lost ones can be asked for
// again
namespace mirage::moldudp64
{

// a count of 0 is a heartbeat, 0xFFFF ends the session
inline constexpr std::uint16_t END_OF_SESSION = 0xFFFF;
inline constexpr std::size_t HEADER_SIZE = 20;

struct Packet
{
    Alpha<10> session{};
    // of the first message, or the next one for a heartbeat
    std::uint64_t sequence_number = 0;
    std::uint16_t count = 0;
    std::vector<std::string> messages{};
};

auto encode(const Packet& packet) -> std::string;
// nullopt if the packet is cut short or its message blocks don't add up
auto decode(std::string_view bytes) -> std::optional<Packet>;

// what a client sends to the retransmission server
struct Request
{
    Alpha<10> session{};
    std::uint64_t sequence_number = 0;
    std::uint16_t count = 0;
};

auto encode(const Request& request) -> std::string;
auto decode_request(std::string_view bytes) -> std::optional<Request>;

// numbers messages, packs them into packets and keeps them for retransmission requests
class Publisher
{
public:
    // packets never go over `max_packet_size` bytes, unless one message alone is bigger
    explicit Publisher(std::string session, std::size_t max_packet_size = 1400);

    auto publish(std::vector<std::string> messages) -> std::vector<std::string>;
    auto heartbeat() const -> std::string;
    auto end_of_session() const -> std::string;
    // nullopt for another session or messages not sent yet
    auto answer(std::string_view request) const -> std::optional<std::string>;

    auto next_sequence_number() const noexcept -> std::uint64_t;

private:
    // as many messages from `first` (0 based) as fit, up to `limit`
    auto pack(std::size_t first, std::size_t limit) const -> Packet;

    Alpha<10> m_session;
    std::size_t m_max_packet_size;
    // shortcut: keeps every message for the day; trim if memory ever matters
    std::vector<std::string> m_sent{};
};

}  // namespace mirage::moldudp64
