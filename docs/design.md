# mirage design

mirage is an exchange simulator for testing trading strategies safely. Strategies connect to it exactly like
they connect to a real venue (FIX and SBE), so the code under test is the code that goes live. Tests steer it
through a backdoor to reproduce what happens in reality: halts, rejects, self-trades, feed gaps, outages.

## Goals

- Venue agnostic: one matching core; tick size, lot size, quantity limits, price bands, allowed order types and
  self-trade prevention come from per-instrument config, not code.
- Deterministic: same seed and same inputs give the same output, so any failure replays exactly.
- Backdoor: a control channel to arrange the market and inject faults without touching strategy code.
- Market data simulator: sequenced packets with injectable drops, duplicates, reordering and stalls, plus
  snapshots for recovery.

## Non-goals (for now)

- Being a real exchange (no persistence, no clearing).
- Ultra-low latency. Correctness first; optimise the book once benchmarks say so.

## Approaches considered

1. Hard-code one venue per simulator: fastest start, but every new venue is a rewrite.
2. Venue-agnostic core plus config and protocol adapters: chosen. The core sees plain structs; FIX and SBE
   adapters translate. SBE adapters read the venue's published XML schema instead of hand-written layouts.
3. Wrap an existing open-source engine: none cover the backdoor and fault injection we need.

## Architecture

```
strategy --FIX/SBE--> [adapter] --Request--> Engine --ExecReport--> [adapter] --> strategy
                                               |
                                            MdUpdate
                                               v
                                             Feed --Packet (seq, faults)--> [SBE/MDP encoder] --> strategy
test ------backdoor Command------> control(Exchange&) (halt, reject next, clear book, feed faults, ...)
```

- `Engine`: books per instrument, price-time priority (FIFO), limit and market orders, DAY/IOC/FOK, post-only,
  cancel, replace (quantity down at the same price keeps queue priority; anything else loses it), STP
  (cancel resting or cancel aggressor), trading status (open/halted), validation with typed reject reasons.
- `Feed`: one packet per engine step, sequence numbers assigned before faults so drops show up as gaps.
  Market-by-order updates; market-by-price levels are derived by the encoder.
- `backdoor`: a `Command` variant applied with `control()`. The network form of the backdoor parses into the same
  commands.
- Time is passed in as nanoseconds by the caller, so tests can run on a simulated clock.

## Milestones

1. Core: engine, feed, backdoor, tests. (done in the first commit series)
2. FIX 4.4 session layer (logon, heartbeat, sequence numbers, resend) and order entry over TCP.
3. SBE codec driven by schema XML; iLink 3 style order entry and MDP 3.0 style UDP feed with snapshot channel.
4. Backdoor over the network plus scenario scripts; latency model (ack and feed delay with jitter); replay of
   recorded market data merged into the book; auctions, pro-rata matching, stops, icebergs.

## Left to the builder

- Book data structure (std::map + std::list now, flagged as a shortcut).
- Exact FIX tag set per venue; chosen when we know which venues the strategies trade.
