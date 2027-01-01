// fuzz [ops] [seed]: aborts on the first broken invariant.
#include <cstdio>
#include <cstdlib>
#include <random>
#include "order_book.hpp"
#define CHECK(x) do { if (!(x)) { std::printf("FAIL op %llu seed %u: %s\n", (unsigned long long)i, seed, #x); std::abort(); } } while (0)
int main(int argc, char** argv) {
    const uint64_t n = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 10'000'000;
    const uint32_t seed = argc > 2 ? std::strtoul(argv[2], nullptr, 10) : 1;
    constexpr uint32_t IDS = 512;
    static OrderBook b(IDS);
    static int price[IDS];
    std::mt19937 rng(seed);
    uint64_t rested = 0, maker = 0, removed = 0, i = 0;
    for (; i < n; ++i) {
        const uint32_t id = rng() % IDS, q = 1 + rng() % 100, old = b.open_qty(id), op = rng() % 10;
        int px = rng() % 50 ? 2030 + int(rng() % 40) : (rng() % 2 ? 0 : 4095);
        uint64_t filled = 0;
        auto fill = [&](uint32_t, int, uint32_t v) { filled += v; };
        if (op < 3) {
            CHECK(b.cancel(id) == (old > 0));
            removed += old;
        } else if (op < 5 && old) {
            if (rng() % 2) px = price[id];
            const bool in_place = px == price[id] && q <= old;
            const Result r = b.modify(id, px, q, fill);
            CHECK(r.filled == filled);
            removed += in_place ? old - q : old;
            if (!in_place && r.status == Status::Resting) rested += q - r.filled;
            price[id] = px;
        } else {
            const Result r = b.add(id, rng() % 8, Side(rng() % 2), px, q, Tif(rng() % 8 == 0), fill);
            CHECK(r.filled == filled && r.filled <= q);
            if (r.status == Status::Resting) { rested += q - r.filled; price[id] = px; }
        }
        maker += filled;
        CHECK(b.best_bid() < 0 || b.best_ask() < 0 || b.best_bid() < b.best_ask());
        if (i % 10000 == 0 || i + 1 == n) {
            uint64_t open = 0;
            b.for_each_order([&](uint32_t, Side, int, uint32_t v) { open += v; });
            CHECK(b.check_invariants());
            CHECK(open == rested - maker - removed);  // volume conservation
        }
    }
    for (uint32_t id = 0; id < IDS; ++id) b.cancel(id);
    CHECK(b.best_bid() == -1 && b.best_ask() == -1 && b.check_invariants());
    std::printf("fuzz ok: %llu ops, %llu matched\n", (unsigned long long)n, (unsigned long long)maker);
}
