# tail-lob

A C++17 limit order book pipeline for studying behavior under bursty load: binary decoder, SPSC ring, matching book, and a simulated market maker. Synthetic data only; not a trading system.

## Highlights
- Price-time priority book: GTC, IOC, cancel, modify, and self-trade prevention with no heap allocation on add/cancel/modify.
- Wait-free SPSC ring (`acquire`/`release`) with drop or conflate overflow policies and gap reporting.
- 24-byte ITCH-style decoder with corruption, truncation, and sequence-gap counters.
- Invariant fuzzer (up to 10M operations in full runs): no crossed book, conserved volume, no leaked pool slots.
- Deterministic capture replay with matching state and trade hashes.
- Snapshot recovery after sequence gaps (`./build-rel/replay run cap.bin 300001` simulates loss).

## Architecture
`replay.cpp`: `capture -> Decoder -> SPSC ring ==(thread boundary)==> Order book <-> Market maker`

`bench.cpp`: `Hawkes arrivals -> SPSC ring ==(thread boundary)==> Order book <-> Market maker`

Simulated market maker orders are tracked beside the book and do not mutate it.

## Design Trade-offs
| Choice | Benefit | Cost |
| --- | --- | --- |
| Flat order pool (`id = slot`) | O(1) lookup | IDs must be dense |
| Two-level price bitmap | Best price in two bit scans | Fixed 4096-tick window |
| `alignas(32)` orders | No order straddles a cache line | Padding |
| `alignas(64)` ring indices | Avoids false sharing | Assumes 64-byte lines |
| `acquire`/`release` atomics | Avoids unneeded `seq_cst` | Requires strict SPSC discipline |
| Drop / conflate overflow | Bounded memory, visible loss | Requires resync after loss |
| Skew lookup table (8,193 doubles, cap 4096) | 2.03 vs. 32.17 ns/call vs. `std::tanh` (single microbenchmark on shared test host) | Table memory & fixed bounds |

## Build and Test
Verified locally on **macOS ARM64 (Apple Clang 17.0.0)**; Linux x86-64 commands below reflect the intended GCC workflow:

```bash
cmake -S . -B build-rel -DCMAKE_BUILD_TYPE=Release
cmake --build build-rel -j
ctest --test-dir build-rel --output-on-failure
```

Determinism:
```bash
./build-rel/replay gen cap.bin
./build-rel/replay run cap.bin && ./build-rel/replay run cap.bin
```

Sanitizers:
```bash
cmake --build build-rel -j --target fuzz_asan replay_asan test_spsc_tsan replay_tsan
./build-rel/fuzz_asan && ./build-rel/replay_asan run cap.bin
./build-rel/test_spsc_tsan && ./build-rel/replay_tsan run cap.bin
```

## Latency Replay
Open-loop Hawkes arrivals; service time includes the market maker. Queue wait, service time, and delay from scheduled arrival are reported separately.

```bash
lscpu -e
taskset -c 2,4 ./build/bench 2000000 200000 0.8 1000
```

Writes `summary.csv` and `windows.csv`. Runs with drops are invalid. `scripts/profile.sh 2,4` collects `perf` counters and has not yet been run.

## Experiment: Widening Quotes During Bursts
`./build/backtest`: half-spread 3, plus 2 ticks when a decayed event count (10 ms) exceeds a threshold; 10 synthetic seeds, zero fees.

| Level | Events Flagged | PnL (Better / Worse / Same) |
| --- | --- | --- |
| 150 | < 1% | 0 / 0 / 10 |
| 125 (in code) | ~8-12% | 3 / 4 / 3 |
| 110 | ~31-37% | 4 / 5 / 1 |

No reliable benefit. Levels were compared on the same seeds with no holdout, and kill-switch runs are cut short, confounding comparisons.

## Limitations and Next Steps
- Validate on real order book data with a holdout period.
- Seed 9 has no fills: price reaches quotes without trading through, and the queue model ignores cancels ahead (pessimistic).
- Snapshots arrive every 50,000 messages; quotes stay pulled until a complete snapshot lands.
- `replay` PnL does not reflect latency performance because its flow is synthetic/random.
- See `docs/case_study.md` for performance notes.

## Credits
Quoting concepts follow standard market-making practice as discussed in `fabianbaiertum/Optiver-Hackathon-TUM`. Built with AI assistance.
