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

```mermaid
flowchart LR
    S[Strategy] -- orders --> A[FIX / SBE adapter]
    A --> E[Engine]
    E -- fills, rejects --> A
    A --> S
    E -- book changes --> F[Feed]
    F -- market data --> S
    T[Test] -- backdoor --> E
    T -- backdoor --> F
```

- **Engine**: keeps the order books and matches orders. Best price first, then first come first served.
- **Feed**: sends book changes out as numbered packets. It can lose, repeat or shuffle them on purpose.
- **Backdoor**: lets a test control both: stop trading, reject orders, clear the book, break the feed.
- **Adapter**: speaks FIX or SBE to the strategy and plain structs to the engine. Not built yet.
- Time comes from the caller, so tests can fake the clock.

## Milestones

1. Core: engine, feed, backdoor, tests. (done in the first commit series)
2. FIX 4.4 session layer (logon, heartbeat, sequence numbers, resend) and order entry over TCP.
3. SBE codec driven by schema XML; iLink 3 style order entry and MDP 3.0 style UDP feed with snapshot channel.
4. Backdoor over the network plus scenario scripts; latency model (ack and feed delay with jitter); replay of
   recorded market data merged into the book; auctions, pro-rata matching, stops, icebergs.

## Left to the builder

- Book data structure (std::map + std::list now, flagged as a shortcut).
- Exact FIX tag set per venue; chosen when we know which venues the strategies trade.
