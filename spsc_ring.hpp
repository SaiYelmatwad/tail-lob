#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

// DropNewest: a message that does not fit is discarded.
// ConflateLatest: the newest unsent message is held by the producer (replacing
// any older held one) until space appears; call flush() when the feed is idle.
enum class Overload { DropNewest, ConflateLatest };
enum class Push { Queued, Dropped, Held };

// Wait-free single-producer single-consumer ring. push/flush: one producer
// thread only. pop: one consumer thread only.
template <class T, std::size_t N, Overload P = Overload::DropNewest>
class SpscRing {
    static_assert(N >= 2 && (N & (N - 1)) == 0, "capacity must be a power of two");
    static_assert(std::is_trivially_copyable<T>::value, "T must be trivially copyable");
    struct Slot { T value; uint64_t lost_before; };

public:
    Push push(const T& v) {
        if (P == Overload::ConflateLatest && has_pending_ && !flush()) {
            pending_ = v;  // replace the stale held message, and count it
            lose();
            return Push::Held;
        }
        if (write(v)) return Push::Queued;
        if (P == Overload::DropNewest) { lose(); return Push::Dropped; }
        pending_ = v;
        has_pending_ = true;
        return Push::Held;
    }

    // Producer only: lets a lossless producer wait without counting a drop.
    bool has_space() {
        const uint64_t h = head_.load(std::memory_order_relaxed);
        if (h - tail_cache_ == N) tail_cache_ = tail_.load(std::memory_order_acquire);
        return h - tail_cache_ != N;
    }

    // Producer only. True if nothing is left held.
    bool flush() {
        if (has_pending_ && write(pending_)) has_pending_ = false;
        return !has_pending_;
    }

    // lost_before = messages lost between the previous pop and this one.
    bool pop(T& out, uint64_t& lost_before) {
        const uint64_t t = tail_.load(std::memory_order_relaxed);  // own index
        if (t == head_cache_) {
            head_cache_ = head_.load(std::memory_order_acquire);   // see slot writes
            if (t == head_cache_) return false;
        }
        const Slot& s = slots_[t & (N - 1)];
        out = s.value;
        lost_before = s.lost_before;
        tail_.store(t + 1, std::memory_order_release);             // free the slot
        return true;
    }

    uint64_t lost_total() const { return lost_total_.load(std::memory_order_relaxed); }

private:
    bool write(const T& v) {
        const uint64_t h = head_.load(std::memory_order_relaxed);
        if (h - tail_cache_ == N) {
            tail_cache_ = tail_.load(std::memory_order_acquire);   // consumer is done
            if (h - tail_cache_ == N) return false;
        }
        slots_[h & (N - 1)] = {v, gap_};
        gap_ = 0;
        head_.store(h + 1, std::memory_order_release);             // publish the slot
        return true;
    }
    void lose() {  // single writer, so no atomic read-modify-write needed
        ++gap_;
        lost_total_.store(lost_total_.load(std::memory_order_relaxed) + 1,
                          std::memory_order_relaxed);
    }

    // Producer-written line(s)
    alignas(64) std::atomic<uint64_t> head_{0};
    uint64_t tail_cache_ = 0, gap_ = 0;
    std::atomic<uint64_t> lost_total_{0};
    T pending_{};
    bool has_pending_ = false;
    // Consumer-written line
    alignas(64) std::atomic<uint64_t> tail_{0};
    uint64_t head_cache_ = 0;
    alignas(64) std::array<Slot, N> slots_{};
};
