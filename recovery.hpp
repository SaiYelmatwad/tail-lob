#pragma once
#include "protocol.hpp"

// After a sequence gap the book is untrusted: ignore increments until a complete
// snapshot arrives (Begin, resting orders in FIFO order, End with their count).
class Recovery {
    uint32_t expect_ = 1, count_ = 0, ids_;
    bool stale_ = false, loading_ = false;
public:
    uint64_t gaps = 0, resyncs = 0;
    explicit Recovery(uint32_t max_orders) : ids_(max_orders) {}
    bool stale() const { return stale_; }

    // True if m is a normal increment the caller should apply.
    bool on_msg(const WireMsg& m, OrderBook& book) {
        if (m.seq != expect_) { ++gaps; stale_ = true; loading_ = false; }
        expect_ = m.seq + 1;
        if (m.type == Type::SnapBegin) {
            if (stale_) {  // O(ids): recovery is not the hot path
                for (uint32_t i = 0; i < ids_; ++i) book.cancel(i);
                loading_ = true;
                count_ = 0;
            }
            return false;
        }
        if (m.type == Type::SnapEnd) {
            if (loading_ && count_ == m.qty) { stale_ = false; ++resyncs; }
            loading_ = false;
            return false;
        }
        if (m.type == Type::SnapOrder) {
            if (loading_ && book.add(m.id, m.id % 8, m.side, m.price, m.qty).status == Status::Resting) ++count_;
            return false;
        }
        return !stale_;
    }
};
