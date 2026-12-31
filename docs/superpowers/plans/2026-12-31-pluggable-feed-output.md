# Pluggable Feed Output Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Send book changes out as ITCH 5.0 over MoldUDP64 on UDP, picked by `venue.toml`, with feed faults
applied to the wire datagrams and resend requests answered.

**Architecture:** `Feed`'s fault logic moves into `Damage<Datagram>`. A new `FeedOutput<Codec, Framing>`
runs engine packets through `itch::Encoder`, then the existing `moldudp64::Publisher`, then a
`Damage<std::string>`. A new `net::UdpServer` answers resend requests. The server wires it all up when
`[feed]` is set.

**Tech Stack:** C++23, CMake presets (`debug`, `asan`), toml++, the repo's own `expect` test helper in
`tests/support.hpp`.

**Spec:** `docs/superpowers/specs/2026-12-31-pluggable-feed-output-design.md`

## Global Constraints

- No virtual interfaces. Codec and framing are template parameters checked by concepts.
- Every fd lives in `net::UniqueFd`; types follow the rule of zero.
- Files are named after their type (`damage.hpp`, `feed_output.hpp`, `udp_server.hpp`, `itch/encoder.hpp`).
- Lower layers never include higher ones: `net` knows nothing about MoldUDP64 or ITCH; `FeedOutput` knows
  nothing about sockets.
- Comments only for a non-obvious why. Known limits get `// shortcut: <limit>, <when to upgrade>`.
- Commits are one short imperative line, no body, no trailer.
- Run `clang-format -i` on every touched C++ file before committing.
- Build and test: `cmake --build --preset debug && ctest --preset debug --output-on-failure`. New test
  files go in the `foreach` list in `CMakeLists.txt`.

## Review Focus

- A garbage or truncated resend request must give no reply and not crash. Test in Task 3.
- A resend request for messages not sent yet, or for another session, gives no reply. Test in Task 3.
- A paused feed must not heartbeat: heartbeats go through `Damage`, so they're held too. Test in Task 3.
- ITCH limits at the boundary: id 65535, an 8-character symbol and 4 decimals pass; 65536, 9 characters and
  5 decimals fail. Test in Task 2.
- Price conversion for 0 and 4 decimals (12505 with 2 decimals is 1250500 in ITCH). Test in Task 2.

---

### Task 1: Pull feed damage into `Damage<Datagram>`

**Files:**
- Create: `include/mirage/damage.hpp`
- Modify: `include/mirage/feed.hpp`, `src/feed.cpp`
- Test: `tests/feed_test.cpp`

**Interfaces:**
- Produces, in `namespace mirage`, header-only:

```cpp
template <typename Datagram>
class Damage
{
public:
    explicit Damage(std::uint64_t seed = 1) noexcept;
    auto transmit(Datagram datagram) -> std::vector<Datagram>;
    void set_faults(FeedFaults faults) noexcept;
    void drop_next(int count) noexcept;
    void pause() noexcept;
    auto resume() -> std::vector<Datagram>;
};
```

`FeedFaults` moves into `damage.hpp`; `feed.hpp` includes it. `Feed` keeps its public interface and holds a
`Damage<Packet>`. `transmit` must go to the backlog while paused, then do exactly what `Feed::transmit` does
today, calling `chance` in the same order, so seeded runs stay identical.

- [ ] **Step 1: Write the failing test** at the end of `tests/feed_test.cpp`:

```cpp
// damage works on any datagram, e.g. framed bytes
{
    Damage<std::string> damage;
    damage.drop_next(1);
    expect(damage.transmit("a"), std::vector<std::string>{});
    expect(damage.transmit("b"), std::vector<std::string>{"b"});
    damage.pause();
    expect(damage.transmit("c"), std::vector<std::string>{});
    expect(damage.transmit("d"), std::vector<std::string>{});
    expect(damage.resume(), std::vector<std::string>{"c", "d"});
}
```

- [ ] **Step 2: Run it**: `cmake --build --preset debug` fails: `Damage` is not declared.
- [ ] **Step 3: Create `damage.hpp`** by moving the fault members, `transmit`, `chance` (splitmix64) and
  the pause backlog out of `Feed`. `Feed::publish` numbers the packet, then calls `m_damage.transmit`.
- [ ] **Step 4: Run** `ctest --preset debug --output-on-failure`: all pass, including the unchanged
  `feed`, `exchange` and `market_data` tests.
- [ ] **Step 5: Commit**: `git commit -m "Pull feed faults into Damage"`

### Task 2: ITCH encoder

**Files:**
- Create: `include/mirage/itch/encoder.hpp`, `src/itch/encoder.cpp`, `tests/itch_encoder_test.cpp`
- Modify: `include/mirage/itch/message.hpp` (add `CrossTrade`, add it to `Message`), `CMakeLists.txt`

**Interfaces:**
- Consumes: `Packet`, `MdUpdate`, `Instrument`, `encode()` and `decode()` from `fixed_layout.hpp` and
  `itch/message.hpp`.
- Produces, in `namespace mirage::itch`:

```cpp
struct CrossTrade
{
    static constexpr char TYPE = 'Q';
    Header header{};
    std::uint64_t shares = 0;
    Alpha<8> stock{};
    std::uint32_t cross_price = 0;
    std::uint64_t match_number = 0;
    // O opening, C closing, H halt or IPO, I intraday
    char cross_type = 'I';
};

// nullopt if every instrument fits ITCH; otherwise names the first that doesn't and why
auto check(const std::vector<Instrument>& instruments) -> std::optional<std::string>;

class Encoder
{
public:
    Encoder(const std::vector<Instrument>& instruments, Ns midnight);
    // System Event O, then per instrument a Stock Directory and a Stock Trading Action
    auto start() const -> std::vector<std::string>;
    auto encode(const Packet& packet) -> std::vector<std::string>;
};
```

Mapping (from the spec): ADD → `AddOrder`. TRADE with `order_id != 0` → `OrderExecuted`, or
`OrderExecutedWithPrice` (printable `Y`) if the price differs from the order's; match number is
`trade_id`; the next MODIFY or DELETE for that order in the same packet is swallowed. TRADE with
`order_id == 0` → `CrossTrade` with cross type `I`. MODIFY → `OrderCancel` for `old qty - new qty`.
DELETE → `OrderDelete`. STATUS → `StockTradingAction`: CONTINUOUS `T`, AUCTION `Q`, HALTED and CLOSED `H`.
Stock locate = instrument id, tracking number 0, timestamp = `update.time - midnight`, price × 10^(4 −
decimals). Stock Directory: `round_lot_size` = `lot_size`, other fields default. The encoder tracks each
live order's quantity and price.

`check` messages, exactly: `instrument {id}: id must be at most 65535`,
`instrument {id}: symbol "{symbol}" is longer than 8 characters`,
`instrument {id}: ITCH prices have 4 decimals, not {decimals}`,
`instrument {id}: max_qty must fit 32 bits`.

Add the comment on the auction case: `// shortcut: auction fills reach ITCH clients as cancels and
deletes plus one Cross Trade; report each fill as an execution once the engine names the orders`.

- [ ] **Step 1: Write the failing tests** in `tests/itch_encoder_test.cpp`. Use one instrument
  `{.id = 7, .symbol = "ACME", .price_decimals = 2, .lot_size = 10}` and `midnight = 1000`. Decode each
  returned string with `itch::decode` and check with `std::get<...>`:
  - `start()` gives 3 messages: `SystemEvent{event_code 'O'}`, `StockDirectory{stock "ACME",
    round_lot_size 10}`, `StockTradingAction{trading_state 'H'}` (initial status CLOSED).
  - ADD id 5 BUY 12505 qty 30 at time 1500 → `AddOrder{stock_locate 7, timestamp 500,
    order_reference_number 5, side 'B', shares 30, price 1250500}`.
  - TRADE on order 5, qty 10, price 12505, trade_id 9, then MODIFY order 5 to qty 20, in one packet →
    exactly one message, `OrderExecuted{order_reference_number 5, executed_shares 10, match_number 9}`.
  - MODIFY order 5 to qty 15 → `OrderCancel{cancelled_shares 5}`.
  - TRADE on order 5 qty 15 then DELETE order 5 → exactly one `OrderExecuted`.
  - TRADE with order_id 0, qty 40, price 12000, trade_id 11 → `CrossTrade{shares 40, stock "ACME",
    cross_price 1200000, match_number 11}`.
  - DELETE of a resting order → `OrderDelete`.
  - STATUS CONTINUOUS → `'T'`, AUCTION → `'Q'`, HALTED → `'H'`.
  - Review focus: an instrument with 0 decimals and price 125 gives ITCH price 1250000; with 4 decimals
    12505 stays 12505.
  - Review focus: `check` passes id 65535, symbol "ABCDEFGH", 4 decimals; it fails id 65536, symbol
    "ABCDEFGHI", 5 decimals and `max_qty = 1LL << 32`, each with its exact message above.
- [ ] **Step 2: Run**: build fails, `itch/encoder.hpp` missing.
- [ ] **Step 3: Implement** `CrossTrade`, `check` and `Encoder` in the files above. Live orders go in a
  `std::vector` or `std::flat_map` keyed by order id, per the repo's container rule.
- [ ] **Step 4: Run** `ctest --preset debug -R itch --output-on-failure`: passes.
- [ ] **Step 5: Commit**: `git commit -m "Add an ITCH encoder for engine book changes"`

### Task 3: `FeedOutput`

**Files:**
- Create: `include/mirage/feed_output.hpp`, `tests/feed_output_test.cpp`
- Modify: `CMakeLists.txt`

**Interfaces:**
- Consumes: `Damage<std::string>` (Task 1), `itch::Encoder` (Task 2), `moldudp64::Publisher`.
- Produces, header-only, in `namespace mirage`:

```cpp
template <typename C>
concept feed_codec = requires(C codec, const C& view, const Packet& packet) {
    { view.start() } -> std::same_as<std::vector<std::string>>;
    { codec.encode(packet) } -> std::same_as<std::vector<std::string>>;
};

template <typename F>
concept feed_framing =
    requires(F framing, const F& view, std::vector<std::string> messages, std::string_view request) {
        { framing.publish(messages) } -> std::same_as<std::vector<std::string>>;
        { view.heartbeat() } -> std::same_as<std::string>;
        { view.end_of_session() } -> std::same_as<std::string>;
        { view.answer(request) } -> std::same_as<std::optional<std::string>>;
    };

// engine packets to wire datagrams: codec, then framing, then damage; knows nothing about sockets
template <feed_codec Codec, feed_framing Framing>
class FeedOutput
{
public:
    FeedOutput(Codec codec, Framing framing, std::uint64_t seed = 1);
    auto start(Ns now) -> std::vector<std::string>;
    auto publish(const std::vector<Packet>& packets, Ns now) -> std::vector<std::string>;
    // a heartbeat once nothing has gone out for a second
    auto on_timer(Ns now) -> std::vector<std::string>;
    // resend replies skip damage
    auto answer(std::string_view request) const -> std::optional<std::string>;
    auto end_of_session() const -> std::string;
    auto damage() -> Damage<std::string>&;
};
```

Each packet's messages go to one `framing.publish` call, so packet boundaries hold. Heartbeats go
through `Damage` like any datagram. "Sent" for the heartbeat timer means handed to `Damage`.

- [ ] **Step 1: Write the failing tests** in `tests/feed_output_test.cpp`, with the Task 2 instrument,
  `FeedOutput output(itch::Encoder(instruments, 0), moldudp64::Publisher("FEED1"))`, and three one-ADD
  packets:
  - `start(0)` returns one datagram whose `moldudp64::decode` has session `"FEED1"`, sequence 1, count 3.
  - After `output.damage().drop_next(1)`, publishing the three packets at time 0 (one call each) returns two
    datagrams with sequence numbers 5 and 6; message 4 is the gap.
  - `answer(encode(moldudp64::Request{.session = alpha<10>("FEED1"), .sequence_number = 4, .count = 1}))`
    decodes to sequence 4 with one message, an `AddOrder`.
  - `on_timer(500'000'000)` is empty; `on_timer(2'000'000'000)` is one datagram with count 0 and
    sequence 7.
  - Review focus: `answer("junk")` and `answer("")` are `nullopt`; a request for sequence 50, and one for
    session `"OTHER"`, are `nullopt`.
  - Review focus: after `output.damage().pause()`, `on_timer(10'000'000'000)` is empty, and
    `output.damage().resume()` then returns the held heartbeat.
- [ ] **Step 2: Run**: build fails, `feed_output.hpp` missing.
- [ ] **Step 3: Implement** `FeedOutput` and the two concepts in `feed_output.hpp`.
- [ ] **Step 4: Run** `ctest --preset debug -R feed_output --output-on-failure`: passes.
- [ ] **Step 5: Commit**: `git commit -m "Add FeedOutput to frame and damage the feed"`

### Task 4: Rebuild books from wire bytes

**Files:**
- Modify: `tests/market_data_test.cpp`

**Interfaces:**
- Consumes: `FeedOutput<itch::Encoder, moldudp64::Publisher>` (Task 3), `itch::decode`,
  `moldudp64::decode`, the existing `Run`, `Random`, `engine_book` and `instruments()`.

- [ ] **Step 1: Write the test.** Rename the third instrument's symbol `"SCHEDULED"` to `"SCHEDULE"` so
  every instrument passes `itch::check`. Add an `ItchBook` next to `FeedBook` that applies decoded ITCH
  messages per stock locate: `AddOrder` adds, `OrderExecuted`, `OrderExecutedWithPrice` and `OrderCancel` shrink and remove at 0,
  `OrderDelete` removes, `StockTradingAction` sets the state. Add `void itch_feed(std::uint64_t seed, int
  steps)`: build a `Run`, a `FeedOutput` with `midnight = 0`, decode `start(0)`, then for each
  `run.step(false)` decode every datagram from `publish` and check that each `ItchBook`, as
  `in_priority_order()` strings with prices converted back to engine units, equals
  `engine_book(run.exchange, id)`. Its state must equal the engine status mapped the same way as the
  encoder (`H` for both halted and closed). Call it from `main` for seeds 1 to 20, 2000 steps each, like
  `clean_feed`.
- [ ] **Step 2: Run** `ctest --preset debug -R market_data --output-on-failure`. If it fails, the bug is
  in the encoder: fix it there and add the case to `itch_encoder_test.cpp`.
- [ ] **Step 3: Commit**: `git commit -m "Rebuild books from ITCH over MoldUDP64 in the market data test"`

### Task 5: `net::UdpServer`

**Files:**
- Create: `include/mirage/net/udp_server.hpp`, `src/net/udp_server.cpp`
- Test: `tests/net_test.cpp`

**Interfaces:**
- Produces, in `namespace mirage::net`:

```cpp
// where a datagram came from, so a reply can go back
struct Peer
{
    std::uint32_t address = 0;
    std::uint16_t port = 0;
};

struct Datagram
{
    Peer from{};
    std::string bytes{};
};

// a bound UDP port that reads without blocking and replies to senders; knows nothing about the protocol
class UdpServer
{
public:
    static auto open(const std::string& host, int port) -> std::expected<UdpServer, std::string>;
    auto port() const -> int;
    // every datagram waiting now; empty if none
    auto receive() -> std::vector<Datagram>;
    void reply(const Peer& to, std::string_view bytes);
};
```

Socket flags as in `UdpSender`: `SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC`. `open` errors read like
`UdpSender`'s: `host "{host}" is not an IPv4 address`, `cannot listen on {host}:{port}: {strerror}`.

- [ ] **Step 1: Write the failing test** in `tests/net_test.cpp`: open a `UdpServer` on
  `"127.0.0.1", 0`; `receive()` is empty; a raw client socket bound to an ephemeral port sends `"ask"` to
  `server->port()`; `receive()` returns one datagram with bytes `"ask"`; `reply(from, "answer")`; the
  client reads `"answer"` with the file's existing `receive` helper. `UdpServer::open("nowhere", 1)` fails.
- [ ] **Step 2: Run**: build fails, `udp_server.hpp` missing.
- [ ] **Step 3: Implement** in `src/net/udp_server.cpp`, `recvfrom` in a loop until `EAGAIN`.
- [ ] **Step 4: Run** `ctest --preset debug -R net --output-on-failure`: passes.
- [ ] **Step 5: Commit**: `git commit -m "Add UdpServer for resend requests"`

### Task 6: `[feed]` config and server wiring

**Files:**
- Modify: `include/mirage/venue.hpp`, `src/venue.cpp`, `tests/venue_test.cpp`, `server/main.cpp`,
  `venues/example/venue.toml`, `docs/design.md`

**Interfaces:**
- Consumes: everything above.
- Produces, in `venue.hpp`:

```cpp
struct FeedSettings
{
    // only "itch" and "moldudp64" for now; the parser refuses anything else
    std::string codec = "itch";
    std::string framing = "moldudp64";
    std::string session = "FEED";
    std::string host = "127.0.0.1";
    int port = 9880;
    int resend_port = 9881;
};
// in Venue:
std::optional<FeedSettings> feed{};
```

Parser rules: keys `codec`, `framing`, `session`, `host`, `port`, `resend_port`; unknown keys fail through
`check_keys`. Errors, exactly: `unknown codec "{value}"; use one of "itch"`,
`unknown framing "{value}"; use one of "moldudp64"`, `session must be 1 to 10 characters`,
`resend_port must be between 0 and 65535`. `host` and `port` use `read_listener`.

- [ ] **Step 1: Write the failing tests** in `tests/venue_test.cpp`, in its existing style: a `[feed]`
  table with all six keys parses into `venue.feed`; no `[feed]` leaves it `nullopt`; each error above
  is reported at its line; `[feed]\nmulticast = 1` reports the unknown key.
- [ ] **Step 2: Run**: build fails, no `FeedSettings`.
- [ ] **Step 3: Implement the parser** in `src/venue.cpp`, next to `[ouch]`, and add `"feed"` to the
  top-level `check_keys`.
- [ ] **Step 4: Run** `ctest --preset debug -R venue --output-on-failure`: passes.
- [ ] **Step 5: Wire the server.** In `server/main.cpp`, with `venue->feed` set: run `itch::check` on
  the day's instruments and exit 1 with `mirage: {message}` if it fails; open `net::UdpSender` to
  `host:port` and `net::UdpServer` on `host:resend_port`; build
  `FeedOutput(itch::Encoder(instruments, *midnight), moldudp64::Publisher(session), venue->seed)`; send
  `start(now)`. Replace the `shortcut: market data has no transport yet` in `send` so packets from
  `router.route`, `router.advance` and `on_timer` all go through `publish` and out the sender. Each loop
  turn sends `on_timer(now)` and replies to every `receive()` datagram that `answer` accepts. After the
  loop, send `end_of_session()`. Print
  `feed: sending to {host}:{port}, resends on {host}:{resend_port}` (the real resend port from
  `port()`) with the other listening lines.
- [ ] **Step 6: Add `[feed]`** to `venues/example/venue.toml` after `[ouch]`, with the six keys, host
  `127.0.0.1`, port 9880, resend port 9881, session `"FEED"`, and a one-line comment saying it's ITCH
  over MoldUDP64.
- [ ] **Step 7: Check the server by hand.** Run `build/debug/mirage venues/example` in the background,
  with a Python UDP socket bound to `127.0.0.1:9880` (run Python with `-I` from the scratchpad). Expect
  the `feed:` line, and a first datagram whose bytes 0 to 9 are `FEED      ` and whose count (bytes 18
  to 19) is 1 + 2 × the number of instruments. Send a MoldUDP64 request for sequence 1, count 1, to
  9881 and expect one reply. Stop the server with SIGINT and expect a datagram with count `0xFFFF`.
- [ ] **Step 8: Update `docs/design.md`**: milestone 8 becomes `(done)` and says ITCH 5.0 over MoldUDP64,
  with SBE output moved to its own milestone; the venue pack tree and `venue.toml` description mention
  `[feed]`; the Feed bullet in Architecture says faults hit the framed datagrams.
- [ ] **Step 9: Run** the full suite in `debug` and `asan`: `ctest --preset debug` and
  `cmake --build --preset asan && ctest --preset asan`, all pass.
- [ ] **Step 10: Commit**: `git commit -m "Send the feed as ITCH over MoldUDP64 from the server"`
