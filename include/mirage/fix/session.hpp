#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mirage/fix/message.hpp"

namespace mirage::fix
{

using MsgSeqNum = std::uint64_t;

// what the session wants done after an input
struct Step
{
    // wire bytes to write to the connection
    std::string bytes{};
    // application messages for the gateway, in order
    std::vector<Message> app{};
    // close the connection after writing `bytes`
    bool close = false;
};

// the exchange side of one counterparty's FIX session; sequence numbers and sent application
// messages outlive connections, so a client that reconnects can ask for what it missed
class Session
{
public:
    Session(std::string our_comp_id, std::string their_comp_id);

    // the counterparty's Logon, the first message on a fresh connection
    auto logon(const Message& logon, std::string begin_string, Ns now) -> Step;
    // any later message on that connection
    auto receive(const Message& message, Ns now) -> Step;
    // sequences and stores an application message; returns its bytes if they can go out now
    auto send(Message message, Ns now) -> Step;
    // heartbeats, test requests, and closing a silent connection
    auto on_timer(Ns now) -> Step;
    void disconnected() noexcept;
    // answers a Logon with a Logout instead
    auto refuse(std::string begin_string, std::string_view text, Ns now) -> Step;

    // faults for the backdoor
    // the next messages jump `count` sequence numbers ahead, as if some were lost
    void skip_outgoing(MsgSeqNum count) noexcept;
    // application messages wait unsequenced until released, like a slow exchange
    void hold(bool on) noexcept;
    auto release(Ns now) -> Step;

    auto connected() const noexcept -> bool;
    auto begin_string() const noexcept -> const std::string&;
    auto next_outgoing() const noexcept -> MsgSeqNum;
    auto next_incoming() const noexcept -> MsgSeqNum;

private:
    struct Sent
    {
        Message message{};
        Ns sending_time = 0;
    };

    // writes an admin message with a fresh sequence number; admin messages are never resent
    void send_admin(Message message, Ns now, Step& step);
    void write(MsgSeqNum seq, const Message& message, Ns now, Step& step, const Sent* resent);
    void resend(MsgSeqNum begin, MsgSeqNum end, Ns now, Step& step);
    void close(std::string_view text, Ns now, Step& step);
    void dispatch(const Message& message, Ns now, Step& step);

    std::string m_ours;
    std::string m_theirs;
    std::string m_begin_string = "FIX.4.4";
    std::string m_appl_ver_id{};
    MsgSeqNum m_next_out = 1;
    MsgSeqNum m_next_in = 1;
    // shortcut: keeps every application message for the day; trim if memory ever matters
    std::map<MsgSeqNum, Sent> m_sent{};
    std::vector<Message> m_held{};
    bool m_holding = false;
    bool m_connected = false;
    Ns m_heartbeat = 0;
    Ns m_last_sent = 0;
    Ns m_last_received = 0;
    std::optional<Ns> m_test_request_sent{};
    // set while waiting for a resend we asked for; holds the highest sequence number seen
    std::optional<MsgSeqNum> m_resend_until{};
};

}  // namespace mirage::fix
