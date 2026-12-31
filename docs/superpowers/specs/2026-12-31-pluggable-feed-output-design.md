# Pluggable feed output

Milestone 8 in `docs/design.md`.

## Why

Order entry already speaks real protocols, but market data stops at in-memory packets that the server throws
away. A strategy's feed handler never gets exercised. This milestone sends book changes out as real wire
bytes, in the format the venue pack names, so a strategy reads them with its own feed handler.

## Goals

- `venue.toml` picks the feed's codec and framing. The first pair is ITCH 5.0 over MoldUDP64.
- The server sends the feed over UDP and answers MoldUDP64 resend requests.
- Feed faults (drop, duplicate, reorder, pause) damage the wire datagrams, so a drop shows up as a MoldUDP64
  gap that a client can ask to have resent.
- A client that only sees the wire bytes can rebuild every book exactly.

## Not now

- SBE output. Which schema message and fields carry each book change depends on the venue, so it needs a
  mapping file that drives the sbepp codec. That's its own milestone.
- Snapshots on the wire. ITCH has none; a late joiner asks MoldUDP64 for everything from message 1.
- Reaching feed faults over the network. That's milestone 9. Until then only in-process tests set them.
- Multicast interface and TTL settings. `UdpSender`'s existing shortcut stays.

## Anti-goals

- A gap a client can't see. Any fault that hides a drop from the sequence numbers defeats the point.
- Venue-specific C++. ITCH and MoldUDP64 are protocols, not venues.
- Runtime dispatch (virtual interfaces). Codec and framing are template parameters.

## Approaches

1. **Keep damage in `Feed`, frame what comes out.** Smallest change, but wrong: a dropped packet never
   gets MoldUDP64 numbers, so the client sees no gap. A reordered packet gets numbered in arrival order,
   so the reorder disappears too.
2. **Mark dropped packets instead of removing them**, so the framer can still number them. Fixes drops but
   not reorders, and every in-memory consumer has to learn to skip marked packets.
3. **Frame first, damage the datagrams.** Pull `Feed`'s damage logic into a class template that works on
   any datagram type. `Feed` keeps using it on in-memory packets, and the new wire output uses it on
   framed bytes. **Picked**: it's the only one where drops and reorders both reach the wire, and the
   in-memory path doesn't change.

## Design

### Damage

`Damage<Datagram>` holds what `Feed` holds today for faults: `FeedFaults`, the drop count, the pause
backlog, the held packet and the splitmix64 state. Its interface is `Feed`'s fault interface:
`set_faults`, `drop_next`, `pause`, `resume`, and `transmit(Datagram) -> std::vector<Datagram>`.

`Feed` becomes numbering plus a `Damage<Packet>`. Its public interface and behavior don't change, and the
existing feed and market data tests must pass untouched.

### ITCH encoder

`itch::Encoder` turns numbered engine packets into ITCH message bodies:
`encode(const Packet&) -> std::vector<std::string>`. It's built from the instruments and the day's
midnight, and `start() -> std::vector<std::string>` gives the opening messages: System Event `O`, then a
Stock Directory and a Stock Trading Action (its initial status) for each instrument.

| Engine update | ITCH |
|---|---|
| ADD | Add Order `A` |
| TRADE with a passive order | Order Executed `E` (Order Executed With Price `C` if the trade price isn't the order's), match number = trade id. The passive order's MODIFY or DELETE that follows is swallowed, since the execution already shrinks or removes it on the client |
| TRADE with order id 0 (auction) | Cross Trade `Q` (new struct) |
| MODIFY | Order Cancel `X` for the shares that left (MODIFY only shrinks) |
| DELETE | Order Delete `D` |
| STATUS | Stock Trading Action `H`: continuous `T`, auction `Q`, halted and closed `H` |

The encoder keeps each live order's quantity, which MODIFY and the swallowing rule need.

Field rules: stock locate is the instrument id. Timestamps are nanoseconds since midnight. Prices are
converted from the instrument's decimals to ITCH's 4. Tracking number is 0.

Before the server starts, the encoder narrows each instrument's price range so the engine refuses prices ITCH can't carry (positive, 32 bits at 4 decimals). It also checks the instruments and refuses to start with a message naming
the instrument if: the id is over 65535, the symbol is over 8 characters, `price_decimals` is over 4, or
`max_qty` is over 2^32 - 1.

### MoldUDP64 framing

The existing `moldudp64::Publisher` is the framing: `publish`, `heartbeat`, `answer`, `end_of_session`. No
change needed.

### Feed output

`FeedOutput<Codec, Framing>` in `include/mirage/feed_output.hpp` wires them up: packets go through the
codec, then the framing, then a `Damage<std::string>`. It knows nothing about sockets.

- `start() -> datagrams`: the codec's opening messages, framed.
- `publish(std::vector<Packet>) -> datagrams`: what goes out on the feed address.
- `on_timer(Ns now) -> datagrams`: a heartbeat after a second with nothing sent.
- `answer(std::string_view request) -> std::optional<std::string>`: the resend reply. Never damaged.
- the fault interface, forwarded to its `Damage`.

Two concepts describe the template parameters, like `order_entry` does for gateways: `feed_codec`
(`start`, `encode`) and `feed_framing` (`publish`, `heartbeat`, `answer`, `end_of_session`).

### Transport

A new `net::UdpServer` binds a port, reads datagrams without blocking along with who sent them, and
replies to the sender. It goes in `include/mirage/net/udp_server.hpp` with a loopback test, owns its fd
through `UniqueFd`, and knows nothing about MoldUDP64.

### Config

`venue.toml` gets an optional `[feed]` table:

```toml
[feed]
codec = "itch"
framing = "moldudp64"
session = "FEED1"
host = "239.1.1.1"
port = 9880
# resend requests come in unicast, so they need their own address
resend_host = "10.0.0.5"
resend_port = 9881
```

`session` must fit MoldUDP64's 10 characters. `codec` and `framing` each accept one value for now. Anything else is a config error at its line,
listing the choices. Unknown keys are errors, as everywhere else in `venue.toml`. The example pack gets
the table, on a loopback address so it runs anywhere.

### Server

With `[feed]` set, the server checks the instruments against the encoder, opens a `UdpSender` to
`host:port` and a `UdpServer` on `resend_port`, and builds a `FeedOutput<itch::Encoder,
moldudp64::Publisher>`. It sends `start()` at once. Every packet the router returns goes through
`publish` and out the sender, replacing today's shortcut that drops them. Each loop turn also runs
`on_timer` and answers waiting resend requests. On stop it sends end of session. It prints
`feed: sending to host:port, resends on resend_port`, like the FIX and OUCH lines.

With no `[feed]`, packets are dropped as today.

## Tests

- `Damage`: today's feed tests already cover it through `Feed`.
- ITCH encoder: each row of the table above, including a trade whose MODIFY or DELETE gets swallowed and
  an auction uncross.
- Book rebuild from bytes: the market data test's random run, but the client rebuilds each book from ITCH
  decoded out of MoldUDP64 datagrams, and must match the engine order for order.
- Feed output: a dropped datagram leaves a MoldUDP64 gap, and a resend request for it returns those
  messages.
- `UdpServer`: loopback receive and reply.

## Left to the builder

- Names inside the new types, and how `FeedOutput` stores the codec and framing.
- Whether the book-rebuild test extends `market_data_test.cpp` or gets its own file.

## Calls made without asking

- An auction's fills show up to ITCH clients as Order Cancel and Order Delete, plus one Cross Trade. The
  books are right, but a client can't tell an auction fill from a cancel. Getting it fully right means
  the engine reporting each auction fill per order. Marked as a shortcut.
- Closed maps to `H` (halted), since ITCH has no closed state.
- The ITCH limits are checked by the encoder at startup, not by the venue parser, so the parser stays
  protocol-free. The cost is no line number in the error.
- Backdoor feed commands through `control()` still reach `Exchange`'s `Feed`. Milestone 9 points them at
  the `FeedOutput` when the server has one; in-process tests call its fault interface directly.
- Resend replies skip damage. A test that wants to break recovery can wait for milestone 9.
