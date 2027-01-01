# BurstBook

A C++17 limit order book pipeline for studying behaviour under bursty load: binary decoder, SPSC ring, matching book and a simulated market maker. Synthetic data only; not a trading system.

## Highlights

- Price-time priority book: GTC, IOC, cancel, modify, self-trade prevention. No heap allocation on add/cancel/modify.
- Wait-free SPSC ring (acquire/release) with drop or conflate overflow policies and gap reporting.
- 24-byte ITCH-style decoder with corruption, truncation and sequence-gap counters.
- 10M-operation invariant fuzzer: no crossed book, volume conserved, no leaked pool slots.
- Replay of one capture reproduces identical state and trade hashes.
- Snapshot recovery after sequence gaps (`./build/replay run cap.bin 300001` simulates loss).

## Architecture

    replay.cpp
    capture -> Decoder -> SPSC ring ==(thread boundary)==> Order book <-> Market maker

    bench.cpp
    Hawkes arrivals -> SPSC ring ==(thread boundary)==> Order book <-> Market maker

The market maker's orders are simulated beside the book and do not affect it.

## Design trade-offs

| Choice | Benefit | Cost |
|---|---|---|
| Flat order pool, id = slot | O(1) lookup | Ids must be dense |
| Two-level price bitmap | Best price in two bit scans | Fixed 4096-tick window |
| `alignas(32)` orders | No order straddles a cache line | Padding |
| `alignas(64)` ring indices | Avoids false sharing | Assumes 64-byte lines |
| acquire/release | No unneeded `seq_cst` | Exactly one producer, one consumer |
| Drop / conflate | Bounded, loss is visible | Book needs resync after loss |
| Skew lookup table | 2.03 vs 32.17 ns/call for `std::tanh`* | 8193 doubles; position limit 4096 |

\* One microbenchmark on a shared test machine.

## Build and test (Linux x86-64, GCC)

    cmake -S . -B build && cmake --build build -j
    ctest --test-dir build --output-on-failure

Determinism:

    ./build/replay gen cap.bin
    ./build/replay run cap.bin && ./build/replay run cap.bin   # hashes must match

Sanitizers:

    cmake --build build -j --target fuzz_asan replay_asan test_spsc_tsan replay_tsan
    ./build/fuzz_asan && ./build/replay_asan run cap.bin
    ./build/test_spsc_tsan && ./build/replay_tsan run cap.bin

## Latency replay

Open-loop Hawkes arrivals; service time includes the market maker. Queue wait, service time and delay from scheduled arrival are reported separately.

    lscpu -e                      # choose two different physical cores
    taskset -c 2,4 ./build/bench 2000000 200000 0.8 1000

Writes `summary.csv` and `windows.csv`. A run with drops is invalid. **Multi-core results are not yet published.** `scripts/profile.sh 2,4` collects `perf` counters; it has not yet been run.

## Experiment: does widening quotes during bursts help?

`./build/backtest`: half-spread 3, plus 2 ticks when a decayed event count (10 ms) exceeds a level; 10 synthetic seeds, zero fees.

| Level | Events flagged | PnL better / worse / same |
|---|---|---|
| 150 | under 1% | 0 / 0 / 10 |
| 125 (in code) | about 8-12% | 3 / 4 / 3 |
| 110 | about 31-37% | 4 / 5 / 1 |

**No reliable benefit.** Levels were compared on the same seeds, with no holdout. Kill-switch runs are cut short, which confounds comparisons.

## Limitations and next steps

- Validate on real order book data with a holdout period.
- Seed 9 has no fills: price reaches the quotes but never trades through, and queue ahead is not exhausted before requoting. The queue model ignores cancels ahead, so it is pessimistic.
- Snapshots arrive every 50,000 messages; quotes stay pulled until the next complete one.
- `replay` PnL says nothing about performance: its flow is random.

Performance notes: [docs/case_study.md](docs/case_study.md).

## Credits

Quoting ideas follow standard market-making practice, as described in [fabianbaiertum/Optiver-Hackathon-TUM](https://github.com/fabianbaiertum/Optiver-Hackathon-TUM). Built with AI assistance.
