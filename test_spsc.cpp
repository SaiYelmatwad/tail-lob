#include <cstdio>
#include <cstdlib>
#include <thread>
#include "spsc_ring.hpp"

#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
struct Msg { uint64_t seq, a, b; };
static Msg make(uint64_t i) { return {i, i * 31, ~i}; }

static void edges() {
    static SpscRing<Msg, 4> d;
    Msg m; uint64_t lost;
    CHECK(!d.pop(m, lost));
    for (uint64_t i = 1; i <= 4; ++i) CHECK(d.push(make(i)) == Push::Queued);
    CHECK(d.push(make(5)) == Push::Dropped && d.lost_total() == 1);
    CHECK(d.pop(m, lost) && m.seq == 1 && lost == 0);
    CHECK(d.push(make(6)) == Push::Queued);
    for (uint64_t want : {2, 3, 4}) CHECK(d.pop(m, lost) && m.seq == want && lost == 0);
    CHECK(d.pop(m, lost) && m.seq == 6 && lost == 1);

    static SpscRing<Msg, 2, Overload::ConflateLatest> c;
    c.push(make(1)); c.push(make(2));
    CHECK(c.push(make(3)) == Push::Held && c.push(make(4)) == Push::Held);
    CHECK(!c.flush() && c.lost_total() == 1);
    CHECK(c.pop(m, lost) && m.seq == 1);
    CHECK(c.flush());
    CHECK(c.pop(m, lost) && m.seq == 2);
    CHECK(c.pop(m, lost) && m.seq == 4 && lost == 1);
}

// lossless: producer backs off until there is room, so nothing may be lost.
template <Overload P>
static void stress(bool lossless, uint64_t count) {
    static SpscRing<Msg, 1024, P> q;
    static std::atomic<uint64_t> consumed{0};
    std::atomic<bool> done{false};
    std::thread producer([&] {
        for (uint64_t i = 1; i <= count; ++i) {
            while (lossless && i - consumed.load(std::memory_order_acquire) > 1000)
                std::this_thread::yield();
            q.push(make(i));
        }
        while (!q.flush()) std::this_thread::yield();
        done.store(true, std::memory_order_release);
    });
    uint64_t prev = 0, got = 0, lost_seen = 0, lost;
    Msg m;
    auto take = [&] {
        if (!q.pop(m, lost)) return false;
        CHECK(m.a == m.seq * 31 && m.b == ~m.seq);   // not torn
        CHECK(m.seq == prev + 1 + lost);             // every gap is reported
        prev = m.seq; ++got; lost_seen += lost;
        consumed.store(got, std::memory_order_release);
        if (!lossless && got % 64 == 0) std::this_thread::yield();  // slow consumer
        return true;
    };
    while (!done.load(std::memory_order_acquire))
        if (!take()) std::this_thread::yield();
    while (take()) {}
    producer.join();
    const uint64_t tail_lost = count - prev;         // drops after the last delivery
    CHECK(got + lost_seen + tail_lost == count);
    CHECK(q.lost_total() == lost_seen + tail_lost);
    if (lossless) CHECK(got == count && q.lost_total() == 0);
    std::printf("sent %llu got %llu lost %llu\n", (unsigned long long)count,
                (unsigned long long)got, (unsigned long long)q.lost_total());
}

int main() {
    edges();
    stress<Overload::DropNewest>(true, 2'000'000);
    stress<Overload::DropNewest>(false, 2'000'000);
    stress<Overload::ConflateLatest>(false, 2'000'000);
    std::puts("All SPSC tests passed");
}
