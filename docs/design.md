# mirage design

mirage is a fake exchange for testing trading strategies. Strategies connect to it like they'd connect to a
real one, so the code we test is the code that goes live. Tests use a backdoor to make it act like the real
world: halts, rejects, lost packets, dropped connections.

It's not tied to one exchange. Euronext and NSE come first, but adding another should mostly mean writing
files, not code.

## Goals

- **Any exchange.** One engine. A venue pack describes each exchange: rules, message layouts, field mapping.
- **Same result every time.** Same seed and inputs give the same output, so any failure can be replayed.
- **Backdoor.** Tests set up the market and break things without touching strategy code.
- **Real protocols.** Strategies use their own FIX engine (e.g. QuickFIX) or binary client, unchanged.

## Not now

- Being a real exchange. No saving to disk, no clearing.
- Lowest latency. Get it right first, then make it fast once benchmarks say so.
- Scripts inside venue packs. If a rule is too odd for config, it becomes a small named engine feature that
  the config turns on, like pro-rata matching.

## Other ways we could have done it

1. One simulator per exchange. Quick to start, but each new exchange is a rewrite.
2. A shared engine with C++ adapters per exchange. Better, but each exchange still needs new C++.
3. A shared engine with venue packs. This is what we picked. Rules, layouts and mapping are files. New C++ is
   only needed for a new session protocol family, and there aren't many.
4. Wrap an existing engine or FIX library on the exchange side. Those libraries work hard to stop the
   protocol mistakes the backdoor needs to make on purpose.

## What differs between exchanges

| Part | Examples | Where it lives |
|---|---|---|
| Market rules | tick tables, lot size, price limits, order types, self-trade rules, FIFO or pro-rata, trading phases, auctions, schedule | `venue.toml` |
| Message layout | fields, order, types, byte order | SBE XML compiled to C++ by sbepp at build time; fixed layouts (ITCH, OUCH, NNF) as C++ structs |
| Field mapping | venue `Price` with 4 decimals to engine `price`, venue order type `2` to `LIMIT` | `mapping.toml` |
| Session rules | login, heartbeats, sequence numbers, recovering missed messages | C++, one module per protocol family |

## Venue packs

```
venues/
  euronext/
    venue.toml        rules, phases, tick tables, instruments, ports
    oe-fix.xml        FIX 5.0SP2 dictionary
    mdg-sbe.xml       Optiq market data schema, as Euronext publishes it
    mapping.toml      venue fields <-> engine fields
  nse/
    venue.toml
    mapping.toml
```

## Architecture

```mermaid
flowchart LR
    S[Strategy] <--> P[Session]
    P <--> C[Codec]
    C <--> M[Mapping]
    M <--> E[Engine]
    E --> F[Feed]
    F --> C
    T[Test] -- backdoor --> E & F & P
```

- **Session** talks to the strategy over TCP or UDP: login, heartbeats, sequence numbers, recovery. There's
  one module per family: FIX, SBE over TCP, fixed binary (NNF style), SoupBinTCP, multicast feed with
  recovery.
- **Codec** turns bytes into fields and back, all at compile time. FIX tag=value is our own. sbepp generates
  SBE codecs from the venue's XML during the build (`sbeppc_compile_schema` in CMake), so a new schema release
  is a file swap. Fixed layouts (ITCH, OUCH, NNF) are plain structs that list their fields once, and one
  generic codec writes them big-endian. A generator would be more code than they are.
- **Mapping** turns named fields into engine requests, and engine results back into venue messages, using
  `mapping.toml`.
- **Router** owns the exchange's clock and backdoor. It passes reports between order entry gateways, so a
  trade between two protocols reaches both sides. Gateways meet the `order_entry` concept and are template
  parameters of the router, so there's no runtime dispatch.
- **Transport** (`mirage::net`) is `TcpServer` for order entry and `UdpSender` for feeds. They only move
  bytes. The server program wires them to gateways.
- **Engine** keeps the order books and matches orders using the rules in `venue.toml`. It knows nothing about
  protocols.
- **Feed** numbers book changes and sends them. It can lose, repeat, shuffle or hold them on purpose.
- **Backdoor** lets a test control the engine, the feed and the sessions: stop trading, reject orders, clear
  the book, break the feed, drop a connection, skip a sequence number, hold back acks.
- Time comes from the caller, so tests can fake the clock.

## Checking it's really generic

Besides Euronext and NSE, we'll build a third venue pack from fully public specs: NASDAQ OUCH for orders and
ITCH for market data. If that needs no engine or codec changes, the design holds.

## Milestones

1. **Core** (done): engine, feed, backdoor, tests, CI.
2. **Engine rules** (done): tick tables by price, trading phases and schedule, auctions, static and dynamic
   price limits that reject, halt or start an auction.
3. **Venue config** (done): `venue.toml` loaded with toml++ (`[defaults]` shared by all instruments, unknown
   keys are errors), and a `mirage` server program that runs a venue pack's trading day.
4. **FIX** (done): tag=value codec, session layer (logon, heartbeat, sequence numbers that survive reconnects,
   resend, gap fill), order entry in FIX 4.2, 4.4 and 5.0 SP2 picked by each client's Logon, session faults, a
   TCP server. Tested with a real QuickFIX client in all three versions. We moved it ahead of the binary
   codecs so strategies could connect sooner.
5. **Binary codecs** (done): sbepp for SBE (Euronext Optiq schema compiled and tested), ITCH 5.0 and OUCH 4.2
   as plain structs.
6. **Euronext pack**: FIX order entry, SBE market data.
7. **NSE pack**: NNF order entry, TBT market data.
8. **Later**: backdoor over the network with scenario scripts, latency model, replay of recorded market data,
   pro-rata, stops, icebergs.

## Open questions

- Which venue first, Euronext or NSE?
- We need the venue specs (Euronext Optiq OEG/MDG, NSE NNF/TBT) for milestones 6 and 7.
- The strategy's QuickFIX settings and logs would show the exact FIX version and fields.

## Left to the builder

- The book data structure. It's std::map + std::list for now, marked as a shortcut.
