#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <random>
#include "order_book.hpp"

static long allocs = 0;
void* operator new(std::size_t n) { ++allocs; if (void* p = std::malloc(n)) return p; throw std::bad_alloc(); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

static void edges() {
    static OrderBook b(16);
    const long before = allocs;
    assert(b.add(0, 1, Side::Sell, 63, 5).status == Status::Resting);
    assert(b.add(1, 2, Side::Sell, 64, 5).status == Status::Resting);   // bitmap word edge
    assert(b.add(0, 1, Side::Buy, 1, 1).status == Status::Rejected);    // duplicate
    assert(b.add(16, 1, Side::Buy, 1, 1).status == Status::Rejected);   // bad id
    assert(b.add(2, 1, Side::Buy, 4096, 1).status == Status::Rejected);
    assert(b.add(2, 1, Side::Buy, -1, 1).status == Status::Rejected);
    assert(b.add(2, 1, Side::Buy, 1, 0).status == Status::Rejected);
    Result r = b.add(2, 3, Side::Buy, 63, 8, Tif::Ioc);
    assert(r.status == Status::Cancelled && r.filled == 5 && !b.open_qty(2));
    assert(b.best_ask() == 64 && b.best_bid() == -1);
    r = b.add(2, 2, Side::Buy, 64, 3);                                  // self trade
    assert(r.status == Status::SelfTrade && r.filled == 0 && b.open_qty(1) == 5);
    assert(!b.modify(1, 5000, 5).filled && b.open_qty(1) == 5);         // bad modify is harmless
    assert(b.modify(1, 64, 2).status == Status::Resting && b.level_qty(Side::Sell, 64) == 2);
    assert(b.add(3, 4, Side::Buy, 0, 1).status == Status::Resting);
    assert(b.add(4, 4, Side::Buy, 4095, 2).filled == 2);                // sweeps to top edge
    assert(b.best_bid() == 0 && b.best_ask() == -1);
    assert(b.cancel(3) && !b.cancel(3) && !b.cancel(999));
    assert(allocs == before);                                           // zero hot-path allocs
}

// Random operations checked against a slow, obviously-correct model.
static void fuzz() {
    struct M { uint32_t qty = 0, owner = 0; int price = 0; Side side = Side::Buy; long seq = 0; };
    static OrderBook b(64);
    M m[64];
    std::mt19937 rng(7);
    long seq = 0;
    auto best = [&](Side s) {
        int x = -1;
        for (int i = 0; i < 64; ++i) {
            if (!m[i].qty || m[i].side != s) continue;
            if (x < 0 || (s == Side::Buy ? m[i].price > m[x].price : m[i].price < m[x].price) ||
                (m[i].price == m[x].price && m[i].seq < m[x].seq)) x = i;
        }
        return x;
    };
    auto add = [&](uint32_t id, uint32_t owner, Side s, int px, uint32_t q, Tif t) {
        uint32_t left = q;
        while (left) {
            int x = best(s == Side::Buy ? Side::Sell : Side::Buy);
            if (x < 0 || (s == Side::Buy ? m[x].price > px : m[x].price < px)) break;
            if (m[x].owner == owner) return Result{Status::SelfTrade, q - left};
            uint32_t f = std::min(left, m[x].qty);
            left -= f; m[x].qty -= f;
        }
        if (!left) return Result{Status::Filled, q};
        if (t == Tif::Ioc) return Result{Status::Cancelled, q - left};
        m[id] = {left, owner, px, s, ++seq};
        return Result{Status::Resting, q - left};
    };
    for (int i = 0; i < 200000; ++i) {
        uint32_t id = rng() % 64, q = 1 + rng() % 20, owner = rng() % 4;
        int px = 50 + rng() % 30, op = rng() % 4;
        if (op == 0) {
            assert(b.cancel(id) == (m[id].qty > 0));
            m[id].qty = 0;
        } else if (op == 1 && m[id].qty) {
            Result want{Status::Resting, 0};
            if (rng() % 2) px = m[id].price;
            if (px == m[id].price && q <= m[id].qty) m[id].qty = q;
            else { M old = m[id]; m[id].qty = 0; want = add(id, old.owner, old.side, px, q, Tif::Gtc); }
            Result got = b.modify(id, px, q);
            assert(got.status == want.status && got.filled == want.filled);
        } else if (!m[id].qty) {
            Side s = rng() % 2 ? Side::Buy : Side::Sell;
            Tif t = rng() % 5 ? Tif::Gtc : Tif::Ioc;
            Result want = add(id, owner, s, px, q, t), got = b.add(id, owner, s, px, q, t);
            assert(got.status == want.status && got.filled == want.filled);
        }
        for (uint32_t k = 0; k < 64; ++k) assert(b.open_qty(k) == m[k].qty);
        int bb = best(Side::Buy), ba = best(Side::Sell);
        assert(b.best_bid() == (bb < 0 ? -1 : m[bb].price));
        assert(b.best_ask() == (ba < 0 ? -1 : m[ba].price));
    }
}

int main() { edges(); fuzz(); std::puts("All tests passed"); }
