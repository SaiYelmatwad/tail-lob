// Open-loop Hawkes microburst replay.
// Usage: ./bench [events] [mu_per_sec] [branching<1] [beta_per_sec]
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <thread>
#include <vector>
#include "order_book.hpp"
#include "spsc_ring.hpp"
#include "strategy.hpp"
#ifdef __linux__
#include <pthread.h>
#include <sched.h>
#endif
#if defined(__x86_64__)
#include <x86intrin.h>
static inline uint64_t ticks() {  // rdtscp waits for earlier work; lfence holds back later work
    unsigned aux; uint64_t t = __rdtscp(&aux); _mm_lfence(); return t;
}
#else
static inline uint64_t ticks() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
#endif

struct Msg { uint32_t idx, id; int price; uint32_t qty; Side side; bool cancel; uint64_t t_enq; };
struct Rec { uint64_t intended = 0, enq = 0, deq = 0, app = 0; };

static bool pin(int cpu) {
#ifdef __linux__
    if (cpu < 0) return false;
    cpu_set_t s; CPU_ZERO(&s); CPU_SET(cpu, &s);
    return pthread_setaffinity_np(pthread_self(), sizeof s, &s) == 0;
#else
    (void)cpu; return false;
#endif
}

int main(int argc, char** argv) {
    const uint32_t N = argc > 1 ? std::strtoul(argv[1], nullptr, 10) : 2'000'000;
    const double mu = argc > 2 ? std::atof(argv[2]) : 200'000;
    const double br = argc > 3 ? std::atof(argv[3]) : 0.8;
    const double beta = argc > 4 ? std::atof(argv[4]) : 1000;
    if (N < 1000 || mu <= 0 || br < 0 || br >= 1 || beta <= 0) return std::puts("bad arguments"), 1;
    const uint32_t warm = N / 10, IDS = 1 << 17;

    // CPUs this process may use (physical-core siblings are not detected).
    int cpu[2] = {-1, -1};
#ifdef __linux__
    cpu_set_t allowed; CPU_ZERO(&allowed);
    sched_getaffinity(0, sizeof allowed, &allowed);
    for (int i = 0, k = 0; i < CPU_SETSIZE && k < 2; ++i)
        if (CPU_ISSET(i, &allowed)) cpu[k++] = i;
#endif
    const bool shared = cpu[1] < 0;
    if (shared) std::puts("WARNING: no two separate CPUs; latency numbers are NOT meaningful");
    auto relax = [&] { if (shared) std::this_thread::yield(); };

    // Calibrate ticks per ns and clock overhead.
    const auto c0 = std::chrono::steady_clock::now(); const uint64_t k0 = ticks();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const auto c1 = std::chrono::steady_clock::now(); const uint64_t k1 = ticks();
    const double tpn = double(k1 - k0) / std::chrono::duration<double, std::nano>(c1 - c0).count();
    std::vector<uint64_t> ov(100'000);
    for (auto& v : ov) { uint64_t a = ticks(); v = ticks() - a; }
    std::nth_element(ov.begin(), ov.begin() + ov.size() / 2, ov.end());
    const uint64_t overhead = ov[ov.size() / 2];

    // Pre-generate arrivals (Ogata thinning, exponential kernel) and operations.
    std::mt19937_64 rng(42);
    std::uniform_real_distribution<double> U(1e-12, 1.0);
    std::vector<Msg> ops(N); std::vector<Rec> rec(N);
    std::vector<uint32_t> live;
    double t = 0, excite = 0; uint32_t next_id = 0;
    for (uint32_t i = 0; i < N; ++i) {
        for (;;) {
            const double bound = mu + excite, w = -std::log(U(rng)) / bound;
            t += w; excite *= std::exp(-beta * w);
            if (U(rng) * bound <= mu + excite) break;
        }
        excite += br * beta;
        rec[i].intended = uint64_t(t * 1e9 * tpn);
        Msg& m = ops[i]; m = {i, 0, 0, 0, Side::Buy, false, 0};
        if (live.size() > 1000 && rng() % 2) {
            const size_t j = rng() % live.size();
            m.id = live[j]; m.cancel = true; live[j] = live.back(); live.pop_back();
        } else {
            m.id = next_id++ % IDS; m.side = rng() % 2 ? Side::Buy : Side::Sell;
            m.price = (m.side == Side::Buy ? 2038 : 2048) + int(rng() % 12);
            m.qty = 1 + rng() % 100; live.push_back(m.id);
        }
    }

    static OrderBook book(IDS);
    static SpscRing<Msg, 1 << 16> ring;
    static Strategy mm{Config{}};
    std::atomic<bool> ready{false}, done{false};
    std::atomic<uint64_t> start{0};
    bool pinned_c = false;
    std::thread consumer([&] {
        pinned_c = pin(cpu[shared ? 0 : 1]);
        ready.store(true);
        Msg m; uint64_t lost;
        auto handle = [&] {
            if (!ring.pop(m, lost)) return false;
            const uint64_t deq = ticks();
            const uint64_t now = uint64_t(double(rec[m.idx].intended) / tpn);
            if (lost) mm.on_gap();
            mm.on_time(now, book);
            if (m.cancel) book.cancel(m.id);
            else book.add(m.id, m.id % 8, m.side, m.price, m.qty, Tif::Gtc,
                          [&](uint32_t, int px, uint32_t q) { mm.on_trade(m.side, px, q, now); });
            mm.on_book(now, book);
            const uint64_t app = ticks();
            rec[m.idx].enq = m.t_enq; rec[m.idx].deq = deq; rec[m.idx].app = app;
            return true;
        };
        while (!done.load(std::memory_order_acquire)) if (!handle()) relax();
        while (handle()) {}
    });
    const bool pinned_p = pin(cpu[0]);
    while (!ready.load()) std::this_thread::yield();
    const uint64_t t0 = ticks() + uint64_t(1e6 * tpn);
    for (uint32_t i = 0; i < N; ++i) {
        const uint64_t due = t0 + rec[i].intended;
        while (ticks() < due) relax();
        ops[i].t_enq = ticks();
        ring.push(ops[i]);          // never waits for the consumer
    }
    done.store(true, std::memory_order_release);
    consumer.join();

    auto ns = [&](uint64_t a, uint64_t b) {  // b - a minus clock overhead, clamped at 0
        const uint64_t d = b > a ? b - a : 0;
        return double(d > overhead ? d - overhead : 0) / tpn;
    };
    const char* name[] = {"queue_wait", "service", "intended_to_applied", "producer_lag"};
    auto metrics = [&](uint32_t i) {
        const Rec& r = rec[i]; const uint64_t due = t0 + r.intended;
        return std::array<double, 4>{ns(r.enq, r.deq), ns(r.deq, r.app), ns(due, r.app), ns(due, r.enq)};
    };
    auto pct = [](std::vector<double>& v, double p) {  // v sorted, nearest rank
        return v.empty() ? 0.0 : v[size_t(std::ceil(p * v.size())) - 1];
    };

    FILE* s = std::fopen("summary.csv", "w"); FILE* w = std::fopen("windows.csv", "w");
    if (!s || !w) return std::puts("cannot write CSV"), 1;
    std::fprintf(s, "metric,p50_ns,p99_ns,p99.9_ns,p99.99_ns,max_ns\n");
    for (int k = 0; k < 4; ++k) {
        std::vector<double> v;
        for (uint32_t i = warm; i < N; ++i) if (rec[i].app) v.push_back(metrics(i)[k]);
        std::sort(v.begin(), v.end());
        char line[200];
        std::snprintf(line, sizeof line, "%s,%.0f,%.0f,%.0f,%.0f,%.0f", name[k], pct(v, .5),
                      pct(v, .99), pct(v, .999), pct(v, .9999), pct(v, 1.0));
        std::fprintf(s, "%s\n", line); std::puts(line);
    }
    // 1 ms windows by scheduled arrival time, for plotting.
    std::fprintf(w, "window_ms,offered,dropped,wait_p99_ns,wait_max_ns,service_p99_ns,total_p99_ns,total_max_ns\n");
    const double win = 1e6 * tpn;
    for (uint32_t i = warm; i < N;) {
        const uint64_t id = uint64_t(rec[i].intended / win);
        uint32_t offered = 0, dropped = 0; std::vector<double> q, sv, tot;
        for (; i < N && uint64_t(rec[i].intended / win) == id; ++i) {
            ++offered;
            if (!rec[i].app) { ++dropped; continue; }
            const auto m = metrics(i); q.push_back(m[0]); sv.push_back(m[1]); tot.push_back(m[2]);
        }
        std::sort(q.begin(), q.end()); std::sort(sv.begin(), sv.end()); std::sort(tot.begin(), tot.end());
        std::fprintf(w, "%llu,%u,%u,%.0f,%.0f,%.0f,%.0f,%.0f\n", (unsigned long long)id, offered, dropped,
                     pct(q, .99), pct(q, 1), pct(sv, .99), pct(tot, .99), pct(tot, 1));
    }
    std::fclose(s); std::fclose(w);
    std::printf("pinned=%d/%d clock_overhead=%.0f ns dropped=%llu (any drop = book diverged)\n",
                pinned_p, pinned_c, overhead / tpn, (unsigned long long)ring.lost_total());
}
