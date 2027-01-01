#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <new>
#include "strategy.hpp"
static long allocs = 0;
void* operator new(std::size_t n) { ++allocs; if (void* p = std::malloc(n)) return p; throw std::bad_alloc(); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

int main() {
    static SkewLut lut(100);
    for (int p = -100; p <= 100; ++p) assert(std::fabs(lut(p) - 2 * std::tanh(p / 50.0)) < 1e-12);
    assert(lut(1000) == lut(100));

    static OrderBook b(16);
    static Config c; c.latency_ns = 10; c.vol_mult = 0;
    static Strategy s(c);
    const long before = allocs;
    b.add(0, 1, Side::Buy, 99, 30);
    b.add(1, 2, Side::Sell, 101, 30);
    s.on_book(0, b);
    s.on_time(5, b);  assert(s.live_price(0) == -1);          // still in flight
    s.on_time(10, b); assert(s.live_price(0) == 99 && s.live_price(1) == 101);
    s.on_trade(Side::Sell, 99, 30, 11); assert(s.position() == 0);   // queue ahead first
    s.on_trade(Side::Sell, 99, 10, 12); assert(s.position() == 10);
    s.on_trade(Side::Sell, 98, 100, 13); assert(s.position() == 50); // traded through
    s.on_gap(); s.on_book(20, b); s.on_time(30, b);
    assert(s.live_price(0) == -1 && s.live_price(1) == -1);
    s.on_resync();

    static Config k; k.latency_ns = 0; k.kill_pos = 10; k.vol_mult = 0;
    static Strategy z(k);
    z.on_book(0, b); z.on_time(1, b);
    z.on_trade(Side::Sell, 98, 20, 2); z.on_book(2, b);
    assert(z.st.killed && z.position() == 0);
    z.on_time(3, b); z.on_book(3, b); assert(z.live_price(0) == -1);
    assert(allocs == before);
    std::puts("Strategy tests passed");
}
