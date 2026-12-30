#include "mirage/soupbintcp/session.hpp"

#include <algorithm>
#include <utility>

namespace mirage::soupbintcp
{

namespace
{

constexpr Ns second = 1'000'000'000;
constexpr Ns heartbeat_interval = second;
constexpr Ns silence_limit = 15 * second;

}  // namespace

Session::Session(std::string name)
    : m_name(std::move(name))
{
}

auto Session::login(const LoginRequest& request, Ns now) -> Step
{
    Step step;
    auto requested = parse_numeric(request.requested_sequence_number);
    auto session = stripped({request.requested_session.data(), request.requested_session.size()});
    auto wrong_session = !session.empty() && session != m_name;
    if (!requested || wrong_session)
    {
        step.bytes = frame(encode(LoginRejected{.reason = 'S'}));
        step.close = true;
        return step;
    }
    m_connected = true;
    m_held.clear();
    m_last_received = now;
    auto next = next_sequence_number();
    auto from = *requested == 0 ? next : std::min(*requested, next);
    LoginAccepted accepted{
        .session = right_aligned<10>(m_name),
        .sequence_number = numeric<20>(from),
    };
    step.bytes = frame(encode(accepted));
    m_last_sent = now;
    for (auto seq = from; seq < next; ++seq)
    {
        write(SEQUENCED_DATA, m_sent[seq - 1], now, step);
    }
    return step;
}

auto Session::receive(std::string_view body, Ns now) -> Step
{
    Step step;
    m_last_received = now;
    if (body.empty())
    {
        step.close = true;
        return step;
    }
    switch (body.front())
    {
        case UNSEQUENCED_DATA:
            step.app.emplace_back(body.substr(1));
            break;
        case CLIENT_HEARTBEAT:
            break;
        default:
            // a logout, a second login or garbage all end the connection
            step.close = true;
            break;
    }
    return step;
}

auto Session::send(std::string payload, Ns now) -> Step
{
    Step step;
    m_sent.push_back(std::move(payload));
    if (!m_connected)
    {
        return step;
    }
    if (m_holding)
    {
        m_held.push_back(m_sent.size() - 1);
        return step;
    }
    if (m_skip > 0)
    {
        --m_skip;
        return step;
    }
    write(SEQUENCED_DATA, m_sent.back(), now, step);
    return step;
}

auto Session::on_timer(Ns now) -> Step
{
    Step step;
    if (!m_connected)
    {
        return step;
    }
    if (now - m_last_received > silence_limit)
    {
        step.close = true;
        return step;
    }
    if (now - m_last_sent >= heartbeat_interval)
    {
        write(SERVER_HEARTBEAT, {}, now, step);
    }
    return step;
}

void Session::disconnected() noexcept
{
    m_connected = false;
    m_held.clear();
}

void Session::skip_outgoing(std::uint64_t count) noexcept
{
    m_skip += count;
}

void Session::hold(bool on) noexcept
{
    m_holding = on;
}

auto Session::release(Ns now) -> Step
{
    Step step;
    m_holding = false;
    for (auto index : std::exchange(m_held, {}))
    {
        write(SEQUENCED_DATA, m_sent[index], now, step);
    }
    return step;
}

auto Session::connected() const noexcept -> bool
{
    return m_connected;
}

auto Session::next_sequence_number() const noexcept -> std::uint64_t
{
    return m_sent.size() + 1;
}

void Session::write(char type, std::string_view payload, Ns now, Step& step)
{
    step.bytes += frame(type, payload);
    m_last_sent = now;
}

}  // namespace mirage::soupbintcp
