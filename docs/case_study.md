## Performance Engineering Case Study

Environment: CPU, cores used, kernel, compiler, flags, governor, commit.
Method: same capture, 5+ runs, median and spread. Change one thing at a time.

One block per bottleneck:

### N. <symptom, e.g. "p99.9 service time rises during bursts">
- Evidence: perf counter or flamegraph frame, with its share of samples.
- Hypothesis: why this code causes it.
- Change: commit link and what moved.
- Result:

| Metric | Before | After |
|---|---|---|
| p99 / p99.9 ns | | |
| L1d misses per message | | |
| LLC misses per message | | |
| Branch misses per message | | |

- Trade-off and what did not improve.

### Measured so far
Skew calculation, one microbenchmark on a shared test machine: `std::tanh` 32.17 ns/call, LUT 2.03 ns/call.
Cache and branch counters: not measured.
