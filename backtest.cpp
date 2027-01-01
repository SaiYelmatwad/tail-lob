// Deterministic replay of synthetic Hawkes flow around a random-walk fair value.
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>
#include "strategy.hpp"

struct Ev { uint64_t t; uint32_t id; int price; uint32_t qty; Side side; bool cancel; };

static std::vector<Ev> generate(uint32_t seed) {
    const uint32_t N = 1'000'000, IDS = 1 << 16;
    const double mu = 2000, br = 0.8, beta = 100;
    std::mt19937_64 rng(seed);
    std::uniform_real_distribution<double> U(1e-12, 1.0);
    std::vector<Ev> ev(N);
    std::vector<uint32_t> live;
    double t = 0, ex = 0; int fair = 2048; uint32_t next = 0;
    for (auto& e : ev) {
        for (;;) {
            const double bound = mu + ex, w = -std::log(U(rng)) / bound;
            t += w; ex *= std::exp(-beta * w);
            if (U(rng) * bound <= mu + ex) break;
        }
        ex += br * beta;
        if (U(rng) < 0.01) fair += rng() % 2 ? 1 : -1;
        e = {uint64_t(t * 1e9), 0, 0, 0, Side::Buy, false};
        if (live.size() > 400 && rng() % 2) {
            const size_t j = rng() % live.size();
            e.id = live[j]; e.cancel = true; live[j] = live.back(); live.pop_back();
        } else {
            e.id = next++ % IDS; e.side = rng() % 2 ? Side::Buy : Side::Sell;
            const int off = int(rng() % 8) - 2;  // negative = aggressive
            e.price = e.side == Side::Buy ? fair - off : fair + off;
            e.qty = 1 + rng() % 100; live.push_back(e.id);
        }
    }
    return ev;
}

// Same flow per seed, with and without burst widening.
static const double LEVEL = 125;
int main() {
    const uint32_t IDS = 1 << 16;
    std::printf("seed | burst_add | pnl | max_dd | shares | mo1s | mo5s | killed\n");
    for (uint32_t seed = 1; seed <= 10; ++seed) {
        const std::vector<Ev> ev = generate(seed);
        for (double add : {0.0, 2.0}) {
            static OrderBook book(IDS);
            book = OrderBook(IDS);
            Config c; c.base_half = 3; c.burst_add = add; c.burst_level = LEVEL;
            static Strategy s(c);
            s = Strategy(c);
            for (const Ev& e : ev) {
                s.on_time(e.t, book);
                if (e.cancel) book.cancel(e.id);
                else book.add(e.id, e.id % 8, e.side, e.price, e.qty, Tif::Gtc,
                              [&](uint32_t, int px, uint32_t q) { s.on_trade(e.side, px, q, e.t); });
                s.on_book(e.t, book);
            }
            const Stats& x = s.st;
            std::printf("%u | %.0f | %.0f | %.0f | %llu | %.3f | %.3f | %s\n", seed, add, s.pnl(), x.max_dd,
                (unsigned long long)x.shares, x.mo_n[0] ? x.mo[0] / x.mo_n[0] : 0,
                x.mo_n[1] ? x.mo[1] / x.mo_n[1] : 0, x.killed ? "yes" : "no");
            std::printf("    burst%%=%.2f orders=%llu\n", 100.0 * x.burst_events / x.events, (unsigned long long)x.orders);
        }
    }
}
