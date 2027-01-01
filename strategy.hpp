#pragma once
#include <algorithm>
#include <cstdint>
#include "market_maker.hpp"
#include "order_book.hpp"

// Runs on the book thread, called only BETWEEN complete book operations.
// Our orders are simulated beside the market book and never alter it.
struct Config {
    int limit = 500, kill_pos = 500;
    uint32_t size = 50;
    double base_half = 1.0, vol_mult = 4.0, max_dd = 20000, fee = 0.0;  // ticks x shares
    double burst_add = 0.0, burst_level = 150;  // widen when recent events exceed level
    uint64_t burst_tau_ns = 10'000'000;
    uint64_t latency_ns = 5000;  // quote updates and pulls take this long
};
struct Stats {
    uint64_t events = 0, burst_events = 0, orders = 0, orders_filled = 0, shares = 0, mark_overflow = 0;
    double mo[2] = {0, 0}; uint64_t mo_n[2] = {0, 0};
    double max_dd = 0; int max_abs_pos = 0; bool killed = false;
};

class Strategy {
    struct Own { int price = -1; uint32_t left = 0; uint64_t ahead = 0; bool touched = false; };
    struct Pending { int price = -1; uint64_t due = 0; bool on = false; };
    struct Fill { uint64_t t; int side, price; uint32_t qty; };
    static constexpr uint64_t kCap = 1 << 16;
    static constexpr uint64_t kHorizon[2] = {1'000'000'000ULL, 5'000'000'000ULL};

    Config c_; SkewLut skew_;
    Own own_[2]; Pending pend_[2];  // 0 = bid, 1 = ask
    std::array<Fill, kCap> fills_{};
    uint64_t n_ = 0, cur_[2] = {0, 0};
    double cash_ = 0, mid_ = 0, vol_ = 0, peak_ = 0;
    int pos_ = 0;
    bool stale_ = false;
    double intensity_ = 0;  // decayed event count, cheap stand-in for exp decay
    uint64_t last_t_ = 0;

    void fill(int s, uint32_t q, uint64_t t) {
        Own& o = own_[s];
        const int sign = s == 0 ? 1 : -1;
        o.left -= q;
        if (!o.touched) { o.touched = true; ++st.orders_filled; }
        pos_ += sign * int(q);
        cash_ -= sign * double(q) * o.price + c_.fee * q;
        st.shares += q;
        st.max_abs_pos = std::max(st.max_abs_pos, std::abs(pos_));
        if (n_ - cur_[1] < kCap) fills_[n_++ % kCap] = {t, sign, o.price, q};
        else ++st.mark_overflow;
    }
    void send(int s, int price, uint64_t t) {  // price -1 = pull
        const int live = own_[s].left ? own_[s].price : -1;
        if (!pend_[s].on && price != live) pend_[s] = {price, t + c_.latency_ns, true};
    }

public:
    Stats st;
    explicit Strategy(const Config& c) : c_(c), skew_(c.limit) {}
    int position() const { return pos_; }
    double pnl() const { return cash_ + pos_ * mid_; }
    int live_price(int s) const { return own_[s].left ? own_[s].price : -1; }

    // Call with the time of the next event, BEFORE applying it to the book.
    void on_time(uint64_t t, const OrderBook& b) {
        for (int h = 0; h < 2; ++h)
            while (cur_[h] < n_ && fills_[cur_[h] % kCap].t + kHorizon[h] < t) {
                const Fill& f = fills_[cur_[h]++ % kCap];
                st.mo[h] += f.side * (mid_ - f.price) * f.qty;
                st.mo_n[h] += f.qty;
            }
        for (int s = 0; s < 2; ++s) {
            if (!pend_[s].on || pend_[s].due > t) continue;
            pend_[s].on = false;
            const int p = pend_[s].price, opp = s == 0 ? b.best_ask() : b.best_bid();
            own_[s] = {};
            if (p < 0 || (opp >= 0 && (s == 0 ? p >= opp : p <= opp))) continue;  // post-only
            own_[s] = {p, c_.size, b.level_qty(s == 0 ? Side::Buy : Side::Sell, p), false};
            ++st.orders;
        }
    }
    // Conservative: queue ahead shrinks only through trades, never cancels.
    void on_trade(Side aggressor, int px, uint32_t qty, uint64_t t) {
        const int s = aggressor == Side::Sell ? 0 : 1;
        Own& o = own_[s];
        if (!o.left || (s == 0 ? px > o.price : px < o.price)) return;
        if (px == o.price) {
            const uint64_t used = std::min<uint64_t>(o.ahead, qty);
            o.ahead -= used;
            qty -= uint32_t(used);
        }
        if (const uint32_t q = std::min(qty, o.left)) fill(s, q, t);
    }
    void on_gap() { stale_ = true; }      // feed lost messages: pull until resync
    void on_resync() { stale_ = false; }  // call only after the book is rebuilt

    void on_book(uint64_t t, const OrderBook& b) {
        const int bid = b.best_bid(), ask = b.best_ask();
        intensity_ = intensity_ / (1.0 + double(t - last_t_) / double(c_.burst_tau_ns)) + 1.0;
        last_t_ = t;
        ++st.events;
        st.burst_events += intensity_ > c_.burst_level;
        const bool ok = !stale_ && bid >= 0 && ask > bid;
        if (ok) {
            const double mid = 0.5 * (bid + ask);
            if (mid_ > 0) vol_ += 0.01 * (std::fabs(mid - mid_) - vol_);
            mid_ = mid;
        }
        peak_ = std::max(peak_, pnl());
        st.max_dd = std::max(st.max_dd, peak_ - pnl());
        if (!st.killed && (std::abs(pos_) > c_.kill_pos || peak_ - pnl() > c_.max_dd)) {
            st.killed = true;  // latched; flatten at the touch (assumes enough size)
            const int px = pos_ > 0 ? bid : ask;
            if (pos_ && px >= 0) {
                cash_ += double(pos_) * px - c_.fee * std::abs(pos_);
                pos_ = 0;
            }
        }
        if (st.killed || !ok) { send(0, -1, t); send(1, -1, t); return; }
        Quote q = make_quote(bid, ask, double(b.level_qty(Side::Buy, bid)),
                             double(b.level_qty(Side::Sell, ask)),
                             c_.base_half + c_.vol_mult * vol_ +
                                 (intensity_ > c_.burst_level ? c_.burst_add : 0.0),
                             skew_(pos_));
        q.bid = std::min(q.bid, ask - 1);
        q.ask = std::max(q.ask, bid + 1);
        send(0, pos_ + int(c_.size) <= c_.limit ? q.bid : -1, t);
        send(1, pos_ - int(c_.size) >= -c_.limit ? q.ask : -1, t);
    }
};
