#include <cassert>
#include <cstdio>
#include "recovery.hpp"
int main() {
    static OrderBook b(8);
    Recovery r(8);
    auto msg = [](Type t, uint32_t seq, uint32_t id, int px, uint32_t q) {
        return WireMsg{t, Side::Buy, Tif::Gtc, seq, id, px, q};
    };
    assert(r.on_msg(msg(Type::Add, 1, 1, 10, 5), b));
    b.add(1, 1, Side::Buy, 10, 5);
    assert(!r.on_msg(msg(Type::Add, 3, 2, 11, 5), b) && r.stale());       // gap
    r.on_msg(msg(Type::SnapBegin, 4, 0, 0, 0), b);
    r.on_msg(msg(Type::SnapOrder, 5, 3, 12, 7), b);
    r.on_msg(msg(Type::SnapEnd, 6, 0, 0, 2), b);                           // wrong count
    assert(r.stale());
    r.on_msg(msg(Type::SnapBegin, 7, 0, 0, 0), b);
    r.on_msg(msg(Type::SnapOrder, 8, 3, 12, 7), b);
    r.on_msg(msg(Type::SnapEnd, 9, 0, 0, 1), b);
    assert(!r.stale() && r.resyncs == 1 && b.open_qty(1) == 0 && b.open_qty(3) == 7);
    std::puts("Recovery tests passed");
}
