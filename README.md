# mirage

[![ci](https://github.com/noxfaust/mirage/actions/workflows/ci.yml/badge.svg)](https://github.com/noxfaust/mirage/actions/workflows/ci.yml)

An exchange simulator for testing trading strategies before they touch real money. I want strategies to
connect to it exactly like a real venue, and tests to make it misbehave like one: halts, rejects, self-trades,
feed gaps, stalls.

What's here so far:

- a venue-agnostic matching engine (price-time priority, limit/market, DAY/IOC/FOK, post-only, cancel/replace,
  self-trade prevention, tick tables, lot and quantity checks), configured per instrument
- trading phases on a schedule (closed, auction, continuous, halted), auctions that uncross at one price, and
  price limits that reject orders, halt trading or start an auction
- a market data feed that sequences updates and can drop, duplicate, reorder or stall packets, plus snapshots
  for recovery
- a backdoor for tests to steer all of it
- venue packs: a `venue.toml` describes an exchange's instruments and rules, and the `mirage` server runs it
- FIX order entry over TCP in FIX 4.2, 4.4 and 5.0 SP2, tested against a real QuickFIX client, with faults a
  test can inject: dropped connections, skipped sequence numbers, held acks, refused logons

Everything is deterministic: same seed and same inputs give the same output. Binary protocols (SBE and
fixed-layout ones) are next; see `docs/design.md`.

## Build

```sh
cmake --preset debug && cmake --build --preset debug
ctest --preset debug
```

## Run a venue

```sh
./build/debug/bin/mirage venues/example
```

```
mirage: venue example with 2 instruments
ACME closed
GLOBEX closed
ACME closed -> auction
```

`venues/example/venue.toml` shows every setting. A mistake in it is reported at the exact line, and unknown keys
are errors, so a typo can't quietly switch a rule off.

## Connect a strategy

Point the strategy's FIX engine at the `[fix]` port. With QuickFIX that's:

```ini
[DEFAULT]
ConnectionType=initiator
SocketConnectHost=127.0.0.1
SocketConnectPort=9878
TargetCompID=MIRAGE
HeartBtInt=30
StartTime=00:00:00
EndTime=00:00:00

[SESSION]
BeginString=FIX.4.4
SenderCompID=MY_STRATEGY
```

Any SenderCompID is accepted, and each one is a separate trader. Orders are NewOrderSingle (limit or market;
day, IOC or FOK; ExecInst 6 for post-only), OrderCancelRequest and OrderCancelReplaceRequest. Sequence numbers
survive reconnects, so a strategy that drops out gets what it missed by asking for a resend, like on a real
venue.

## Example

```cpp
#include "mirage/exchange.hpp"

using namespace mirage;

Exchange exchange{.engine = Engine({{.id = 1, .symbol = "ESZ6", .tick_table = {{.tick = 25}}}})};

// arrange the book as some other trader
control(exchange, backdoor::InjectOrder{.order = {.trader = 9, .instrument = 1, .side = Side::SELL,
                                                  .price = 5000, .qty = 10}}, 0);

// lose the next market data packet, then trade into the book
control(exchange, backdoor::DropPackets{.count = 1}, 0);
auto delivery = submit(exchange, NewOrder{.trader = 1, .instrument = 1, .side = Side::BUY,
                                          .price = 5000, .qty = 4}, 1);
// delivery.execs: NEW, then a TRADE for each side; delivery.packets: empty, the feed now has a gap
auto recovery = snapshot(exchange, 1);  // book plus the sequence number to resume from
```
