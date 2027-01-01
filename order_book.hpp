#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

enum class Side : uint8_t { Buy, Sell };
enum class Tif : uint8_t { Gtc, Ioc };
enum class Status : uint8_t { Rejected, Filled, Resting, Cancelled, SelfTrade };
struct Result { Status status; uint32_t filled; };
struct NoFill { void operator()(uint32_t, int, uint32_t) const noexcept {} };

// Single-threaded, price-time priority. Order ids are dense: [0, max_orders),
// assigned by the gateway, so the id IS the pool slot (no hashing).
// Fill callbacks (maker_id, price, qty) must not re-enter the book.
// STP policy: cancel-newest (earlier fills stand, incoming remainder dies).
class OrderBook {
public:
    static constexpr int kLevels = 64 * 64;  // tick window [0, 4096)

    explicit OrderBook(uint32_t max_orders) : pool_(max_orders) {}

    template <class F = NoFill>
    Result add(uint32_t id, uint32_t owner, Side side, int price, uint32_t qty,
               Tif tif = Tif::Gtc, F&& on_fill = F{}) {
        if (id >= pool_.size() || pool_[id].qty || !valid(price, qty))
            return {Status::Rejected, 0};
        const bool buy = side == Side::Buy;
        Book& opp = buy ? asks_ : bids_;
        uint32_t left = qty;
        while (left) {
            const int px = buy ? opp.lowest() : opp.highest();
            if (px < 0 || (buy ? px > price : px < price)) break;
            const uint32_t maker = static_cast<uint32_t>(opp.level[px].head);
            Order& m = pool_[maker];
            if (m.owner == owner) return {Status::SelfTrade, qty - left};
            const uint32_t fill = left < m.qty ? left : m.qty;
            left -= fill;
            m.qty -= fill;
            opp.level[px].total -= fill;
            if (!m.qty) unlink(opp, m);
            on_fill(maker, px, fill);
        }
        if (!left) return {Status::Filled, qty};
        if (tif == Tif::Ioc) return {Status::Cancelled, qty - left};  // no slot used

        Book& own = buy ? bids_ : asks_;
        Level& l = own.level[price];
        pool_[id] = {l.tail, -1, price, left, owner, side};
        if (l.tail < 0) { l.head = static_cast<int>(id); own.set(price); }
        else pool_[l.tail].next = static_cast<int>(id);
        l.tail = static_cast<int>(id);
        l.total += left;
        return {Status::Resting, qty - left};
    }

    bool cancel(uint32_t id) {
        if (!live(id)) return false;
        Order& o = pool_[id];
        Book& b = o.side == Side::Buy ? bids_ : asks_;
        b.level[o.price].total -= o.qty;
        o.qty = 0;
        unlink(b, o);
        return true;
    }

    // qty is the new open quantity. A reduction at the same price keeps priority;
    // anything else re-enters at the back and may match.
    template <class F = NoFill>
    Result modify(uint32_t id, int price, uint32_t qty, F&& on_fill = F{}) {
        if (!live(id) || !valid(price, qty)) return {Status::Rejected, 0};  // order untouched
        Order& o = pool_[id];
        if (price == o.price && qty <= o.qty) {
            (o.side == Side::Buy ? bids_ : asks_).level[price].total -= o.qty - qty;
            o.qty = qty;
            return {Status::Resting, 0};
        }
        const uint32_t owner = o.owner;
        const Side side = o.side;
        cancel(id);
        return add(id, owner, side, price, qty, Tif::Gtc, on_fill);
    }

    Side side_of(uint32_t id) const { return id < pool_.size() ? pool_[id].side : Side::Buy; }
    int best_bid() const { return bids_.highest(); }  // -1 if empty
    int best_ask() const { return asks_.lowest(); }   // -1 if empty
    uint32_t open_qty(uint32_t id) const { return id < pool_.size() ? pool_[id].qty : 0; }
    uint64_t level_qty(Side s, int px) const {
        if (px < 0 || px >= kLevels) return 0;
        return (s == Side::Buy ? bids_ : asks_).level[px].total;
    }

    // Visits live orders: bids then asks, by ascending price, FIFO within a level.
    template <class F>
    void for_each_order(F&& f) const {
        for (const Book* b : {&bids_, &asks_})
            for (int px = 0; px < kLevels; ++px)
                for (int i = b->level[px].head; i >= 0; i = pool_[i].next)
                    f(static_cast<uint32_t>(i), pool_[i].side, px, pool_[i].qty);
    }
    // O(levels + pool) audit: links, totals, bitmaps, crossing and leaked slots.
    bool check_invariants() const {
        std::size_t linked = 0, live_slots = 0;
        for (const Book* b : {&bids_, &asks_})
            for (int px = 0; px < kLevels; ++px) {
                const Level& l = b->level[px];
                uint64_t total = 0;
                int prev = -1;
                for (int i = l.head; i >= 0; i = pool_[i].next) {
                    const Order& o = pool_[i];
                    if (o.prev != prev || o.price != px || !o.qty || ++linked > pool_.size() ||
                        (o.side == Side::Buy) != (b == &bids_)) return false;
                    total += o.qty;
                    prev = i;
                }
                const bool bit = (b->word[px >> 6] >> (px & 63)) & 1;
                if (l.tail != prev || l.total != total || bit != (l.head >= 0)) return false;
            }
        for (const Order& o : pool_) live_slots += o.qty != 0;
        const bool crossed = best_bid() >= 0 && best_ask() >= 0 && best_bid() >= best_ask();
        return linked == live_slots && !crossed;
    }

private:
    // 32-byte aligned: an order never straddles two cache lines.
    struct alignas(32) Order {
        int prev = -1, next = -1, price = 0;
        uint32_t qty = 0, owner = 0;
        Side side = Side::Buy;
    };
    struct Level { int head = -1, tail = -1; uint64_t total = 0; };
    // Two-level bitmap of non-empty prices: best price in two bit scans.
    struct Book {
        std::array<Level, kLevels> level{};
        std::array<uint64_t, 64> word{};
        uint64_t summary = 0;
        void set(int p) { word[p >> 6] |= 1ULL << (p & 63); summary |= 1ULL << (p >> 6); }
        void clear(int p) {
            word[p >> 6] &= ~(1ULL << (p & 63));
            if (!word[p >> 6]) summary &= ~(1ULL << (p >> 6));
        }
        int lowest() const {
            if (!summary) return -1;
            const int w = __builtin_ctzll(summary);
            return (w << 6) + __builtin_ctzll(word[w]);
        }
        int highest() const {
            if (!summary) return -1;
            const int w = 63 - __builtin_clzll(summary);
            return (w << 6) + 63 - __builtin_clzll(word[w]);
        }
    };

    static bool valid(int price, uint32_t qty) { return price >= 0 && price < kLevels && qty; }
    bool live(uint32_t id) const { return id < pool_.size() && pool_[id].qty; }
    // Invariant: an id is live iff qty > 0 iff it is linked in exactly one level.
    void unlink(Book& b, const Order& o) {
        Level& l = b.level[o.price];
        (o.prev < 0 ? l.head : pool_[o.prev].next) = o.next;
        (o.next < 0 ? l.tail : pool_[o.next].prev) = o.prev;
        if (l.head < 0) b.clear(o.price);
    }

    std::vector<Order> pool_;  // sized once, never resized
    Book bids_, asks_;
};
