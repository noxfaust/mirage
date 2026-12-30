#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "mirage/soupbintcp/packet.hpp"
#include "mirage/types.hpp"

namespace mirage::soupbintcp
{

struct Step
{
    std::string bytes{};
    // unsequenced data from the client, for the protocol on top
    std::vector<std::string> app{};
    // after writing `bytes`
    bool close = false;
};

// the server side of one user's SoupBinTCP session; sent messages outlive connections, so a
// client that logs in again can ask for what it missed
class Session
{
public:
    // `name` is the session id clients see in Login Accepted
    explicit Session(std::string name);

    // the first packet on a fresh connection
    auto login(const LoginRequest& request, Ns now) -> Step;
    auto receive(std::string_view body, Ns now) -> Step;
    // stores the message for replays; its bytes come back only if it can go out now
    auto send(std::string payload, Ns now) -> Step;
    // heartbeats after a second of quiet, and closes a client silent for 15
    auto on_timer(Ns now) -> Step;
    void disconnected() noexcept;

    // the next `count` messages are stored but never written, so the client silently misses them
    void skip_outgoing(std::uint64_t count) noexcept;
    // live messages wait until released, like a slow exchange
    void hold(bool on) noexcept;
    auto release(Ns now) -> Step;

    auto connected() const noexcept -> bool;
    auto next_sequence_number() const noexcept -> std::uint64_t;

private:
    void write(char type, std::string_view payload, Ns now, Step& step);

    std::string m_name;
    // shortcut: keeps every message for the day; trim if memory ever matters
    std::vector<std::string> m_sent{};
    // indexes into m_sent
    std::vector<std::size_t> m_held{};
    std::uint64_t m_skip = 0;
    bool m_holding = false;
    bool m_connected = false;
    Ns m_last_sent = 0;
    Ns m_last_received = 0;
};

}  // namespace mirage::soupbintcp
