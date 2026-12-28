#include "mirage/fix/session.hpp"

#include <format>
#include <utility>

namespace mirage::fix
{

namespace
{

constexpr Ns ns_per_second = 1'000'000'000;

auto text_logout(std::string_view text) -> Message
{
    return {.type = "5", .fields = {{58, std::string(text)}}};
}

}  // namespace

Session::Session(std::string our_comp_id, std::string their_comp_id)
    : m_ours(std::move(our_comp_id)),
      m_theirs(std::move(their_comp_id))
{
}

auto Session::logon(const Message& logon, std::string begin_string, Ns now) -> Step
{
    Step step;
    m_begin_string = std::move(begin_string);
    auto seq = find_int(logon, 34);
    auto heartbeat = find_int(logon, 108);
    if (!seq || *seq <= 0 || !heartbeat || *heartbeat < 0)
    {
        close("Logon needs MsgSeqNum and HeartBtInt", now, step);
        return step;
    }
    bool reset = find(logon, 141) == "Y";
    if (reset)
    {
        m_next_in = 1;
        m_next_out = 1;
        m_sent.clear();
    }
    auto received = static_cast<MsgSeqNum>(*seq);
    if (received < m_next_in)
    {
        close(
            std::format("MsgSeqNum too low, expecting {} but received {}", m_next_in, received),
            now, step);
        return step;
    }

    m_connected = true;
    m_heartbeat = *heartbeat * ns_per_second;
    m_last_received = now;
    m_test_request_sent.reset();
    m_resend_until.reset();
    m_appl_ver_id = std::string(find(logon, 1137).value_or("9"));

    Message reply{.type = "A", .fields = {{98, "0"}, {108, std::to_string(*heartbeat)}}};
    if (reset)
    {
        reply.fields.push_back({141, "Y"});
    }
    if (m_begin_string == "FIXT.1.1")
    {
        reply.fields.push_back({1137, m_appl_ver_id});
    }
    send_admin(std::move(reply), now, step);

    if (received > m_next_in)
    {
        m_resend_until = received;
        send_admin({.type = "2", .fields = {{7, std::to_string(m_next_in)}, {16, "0"}}}, now, step);
    }
    else
    {
        m_next_in = received + 1;
    }
    return step;
}

auto Session::receive(const Message& message, Ns now) -> Step
{
    Step step;
    if (!m_connected)
    {
        return step;
    }
    m_last_received = now;
    m_test_request_sent.reset();
    auto seq_number = find_int(message, 34);
    if (!seq_number || *seq_number <= 0)
    {
        close("MsgSeqNum missing", now, step);
        return step;
    }
    auto seq = static_cast<MsgSeqNum>(*seq_number);
    auto new_seq = find_int(message, 36);

    // reset mode ignores sequence numbers entirely, so it is checked first
    if (message.type == "4" && find(message, 123) != "Y")
    {
        if (new_seq && static_cast<MsgSeqNum>(*new_seq) > m_next_in)
        {
            m_next_in = static_cast<MsgSeqNum>(*new_seq);
        }
        return step;
    }
    if (seq > m_next_in)
    {
        // ask once for everything from the gap on; the resent messages fill it in order
        if (!m_resend_until)
        {
            send_admin(
                {.type = "2", .fields = {{7, std::to_string(m_next_in)}, {16, "0"}}}, now, step);
        }
        m_resend_until = std::max(m_resend_until.value_or(0), seq);
        return step;
    }
    if (seq < m_next_in)
    {
        if (find(message, 43) != "Y")
        {
            close(
                std::format("MsgSeqNum too low, expecting {} but received {}", m_next_in, seq), now,
                step);
        }
        return step;
    }

    if (message.type == "4")
    {
        m_next_in = new_seq && static_cast<MsgSeqNum>(*new_seq) > seq
                        ? static_cast<MsgSeqNum>(*new_seq)
                        : seq + 1;
    }
    else
    {
        m_next_in = seq + 1;
        dispatch(message, now, step);
    }
    if (m_resend_until && m_next_in > *m_resend_until)
    {
        m_resend_until.reset();
    }
    return step;
}

auto Session::send(Message message, Ns now) -> Step
{
    Step step;
    if (m_holding)
    {
        m_held.push_back(std::move(message));
        return step;
    }
    auto seq = m_next_out++;
    auto& sent = m_sent[seq] = Sent{.message = std::move(message), .sending_time = now};
    if (m_connected)
    {
        write(seq, sent.message, now, step, nullptr);
    }
    return step;
}

auto Session::on_timer(Ns now) -> Step
{
    Step step;
    if (!m_connected || m_heartbeat <= 0)
    {
        return step;
    }
    if (m_test_request_sent && now - *m_test_request_sent >= m_heartbeat)
    {
        close("no reply to TestRequest", now, step);
        return step;
    }
    // a little slack before suspecting the other side, as QuickFIX does
    if (!m_test_request_sent && now - m_last_received >= m_heartbeat + m_heartbeat / 5)
    {
        m_test_request_sent = now;
        send_admin({.type = "1", .fields = {{112, "TEST"}}}, now, step);
        return step;
    }
    if (now - m_last_sent >= m_heartbeat)
    {
        send_admin({.type = "0"}, now, step);
    }
    return step;
}

void Session::disconnected() noexcept
{
    m_connected = false;
    m_test_request_sent.reset();
    m_resend_until.reset();
}

auto Session::refuse(std::string begin_string, std::string_view text, Ns now) -> Step
{
    Step step;
    m_begin_string = std::move(begin_string);
    close(text, now, step);
    return step;
}

void Session::skip_outgoing(MsgSeqNum count) noexcept
{
    m_next_out += count;
}

void Session::hold(bool on) noexcept
{
    m_holding = on;
}

auto Session::release(Ns now) -> Step
{
    m_holding = false;
    Step step;
    for (auto& message : std::exchange(m_held, {}))
    {
        auto sent = send(std::move(message), now);
        step.bytes += sent.bytes;
    }
    return step;
}

auto Session::connected() const noexcept -> bool
{
    return m_connected;
}

auto Session::begin_string() const noexcept -> const std::string&
{
    return m_begin_string;
}

auto Session::next_outgoing() const noexcept -> MsgSeqNum
{
    return m_next_out;
}

auto Session::next_incoming() const noexcept -> MsgSeqNum
{
    return m_next_in;
}

void Session::send_admin(Message message, Ns now, Step& step)
{
    write(m_next_out++, message, now, step, nullptr);
}

void Session::write(MsgSeqNum seq, const Message& message, Ns now, Step& step, const Sent* resent)
{
    Message full{.type = message.type};
    full.fields = {{49, m_ours}, {56, m_theirs}, {34, std::to_string(seq)}};
    if (resent)
    {
        full.fields.push_back({43, "Y"});
    }
    full.fields.push_back({52, format_time(now)});
    if (resent)
    {
        full.fields.push_back({122, format_time(resent->sending_time)});
    }
    full.fields.insert(full.fields.end(), message.fields.begin(), message.fields.end());
    step.bytes += encode(m_begin_string, full);
    m_last_sent = now;
}

void Session::resend(MsgSeqNum begin, MsgSeqNum end, Ns now, Step& step)
{
    auto last = m_next_out - 1;
    if (end == 0 || end > last)
    {
        end = last;
    }
    begin = std::max<MsgSeqNum>(begin, 1);
    std::optional<MsgSeqNum> gap_start;
    auto fill_gap = [&](MsgSeqNum next)
    {
        if (!gap_start)
        {
            return;
        }
        // admin messages and skipped numbers are replaced by one gap fill per run
        Message gap{.type = "4", .fields = {{123, "Y"}, {36, std::to_string(next)}}};
        Sent marker{.sending_time = now};
        write(*gap_start, gap, now, step, &marker);
        gap_start.reset();
    };
    for (auto seq = begin; seq <= end; ++seq)
    {
        auto found = m_sent.find(seq);
        if (found == m_sent.end())
        {
            gap_start = gap_start.value_or(seq);
            continue;
        }
        fill_gap(seq);
        write(seq, found->second.message, now, step, &found->second);
    }
    fill_gap(end + 1);
}

void Session::close(std::string_view text, Ns now, Step& step)
{
    send_admin(text_logout(text), now, step);
    step.close = true;
    disconnected();
}

void Session::dispatch(const Message& message, Ns now, Step& step)
{
    if (message.type == "0" || message.type == "3" || message.type == "A")
    {
        return;
    }
    if (message.type == "1")
    {
        auto id = find(message, 112).value_or("");
        send_admin({.type = "0", .fields = {{112, std::string(id)}}}, now, step);
        return;
    }
    if (message.type == "2")
    {
        auto begin = find_int(message, 7).value_or(1);
        auto end = find_int(message, 16).value_or(0);
        resend(
            static_cast<MsgSeqNum>(std::max<std::int64_t>(begin, 1)),
            static_cast<MsgSeqNum>(std::max<std::int64_t>(end, 0)), now, step);
        return;
    }
    if (message.type == "5")
    {
        send_admin({.type = "5"}, now, step);
        step.close = true;
        disconnected();
        return;
    }
    step.app.push_back(message);
}

}  // namespace mirage::fix
