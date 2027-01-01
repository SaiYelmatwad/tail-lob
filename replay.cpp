// replay gen <file> [messages] [seed]  |  replay run <file> [drop_every_nth_frame]
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>
#include <vector>
#include "protocol.hpp"
#include "spsc_ring.hpp"
#include "strategy.hpp"
#include "recovery.hpp"

constexpr uint32_t IDS = 1 << 16;
static void mix(uint64_t& h, uint64_t v) {
    for (int i = 0; i < 8; ++i) h = (h ^ ((v >> (8 * i)) & 255)) * 1099511628211ULL;
}

static int gen(const char* path, uint32_t n, uint32_t seed) {
    FILE* f = std::fopen(path, "wb");
    if (!f) return 1;
    std::mt19937 rng(seed);
    static OrderBook mirror(IDS);  // publisher's book, source of snapshots
    uint8_t frame[kFrame];
    uint32_t seq = 0;
    bool ok = true;
    auto put = [&](WireMsg m) {
        m.seq = ++seq;
        encode(m, frame);
        ok = ok && std::fwrite(frame, 1, kFrame, f) == kFrame;
    };
    for (uint32_t i = 1; i <= n; ++i) {
        const uint32_t r = rng() % 100;
        WireMsg m{r < 50 ? Type::Add : r < 75 ? Type::Cancel : r < 90 ? Type::Modify : Type::Trade,
                  Side(rng() % 2), Tif(rng() % 10 == 0), 0, uint32_t(rng() % 4096), 0, uint32_t(1 + rng() % 100)};
        m.price = (m.side == Side::Buy ? 2040 : 2048) + int(rng() % 12);
        put(m);
        if (m.type == Type::Add) mirror.add(m.id, m.id % 8, m.side, m.price, m.qty, m.tif);
        else if (m.type == Type::Cancel) mirror.cancel(m.id);
        else if (m.type == Type::Modify) mirror.modify(m.id, m.price, m.qty);
        if (i % 50000 == 0) {
            uint32_t count = 0;
            put({Type::SnapBegin, Side::Buy, Tif::Gtc, 0, 0, 0, 0});
            mirror.for_each_order([&](uint32_t id, Side s, int px, uint32_t q) {
                put({Type::SnapOrder, s, Tif::Gtc, 0, id, px, q});
                ++count;
            });
            put({Type::SnapEnd, Side::Buy, Tif::Gtc, 0, 0, 0, count});
        }
    }
    return std::fclose(f) || !ok ? 1 : 0;
}

static int run(const char* path, uint64_t drop) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return std::puts("cannot open capture"), 1;
    static SpscRing<WireMsg, 4096> ring;
    static OrderBook book(IDS);
    static Strategy mm{Config{}};  // runs on the book thread
    std::atomic<bool> done{false};
    uint64_t trades = 14695981039346656037ULL, applied = 0;
    std::thread consumer([&] {
        WireMsg m; uint64_t lost;
        Recovery rec(IDS);
        auto one = [&] {
            if (!ring.pop(m, lost)) return false;
            const uint64_t now = uint64_t(m.seq) * 100000;  // logical time: captures carry none
            mm.on_time(now, book);
            const bool apply = rec.on_msg(m, book);
            if (rec.stale()) mm.on_gap(); else mm.on_resync();
            const Side aggressor = m.type == Type::Modify ? book.side_of(m.id) : m.side;
            auto fill = [&](uint32_t maker, int px, uint32_t q) {
                if (m.type != Type::Trade) mm.on_trade(aggressor, px, q, now);
                mix(trades, m.seq); mix(trades, maker); mix(trades, uint64_t(px)); mix(trades, q);
            };
            if (!apply) {}
            else if (m.type == Type::Add) book.add(m.id, m.id % 8, m.side, m.price, m.qty, m.tif, fill);
            else if (m.type == Type::Cancel) book.cancel(m.id);
            else if (m.type == Type::Modify) book.modify(m.id, m.price, m.qty, fill);
            else fill(m.id, m.price, m.qty);
            mm.on_book(now, book);
            ++applied;
            return true;
        };
        while (!done.load(std::memory_order_acquire)) if (!one()) std::this_thread::yield();
        while (one()) {}
        std::printf("gaps_seen=%llu resyncs=%llu stale_at_end=%d\n", (unsigned long long)rec.gaps,
                    (unsigned long long)rec.resyncs, int(rec.stale()));
    });
    static uint8_t buf[1 << 16];
    Decoder d;
    uint64_t frames = 0;
    std::size_t have = 0, got;
    while ((got = std::fread(buf + have, 1, sizeof buf - have, f)) > 0) {
        have += got;
        const std::size_t used = d.decode(buf, have, [&](const WireMsg& m) {
            if (drop && ++frames % drop == 0) return;  // simulated packet loss
            while (!ring.has_space()) std::this_thread::yield();  // lossless
            ring.push(m);
        });
        std::memmove(buf, buf + used, have - used);  // only the partial frame moves
        have -= used;
    }
    const bool read_error = std::ferror(f);
    std::fclose(f);
    d.end_of_stream(have);
    done.store(true, std::memory_order_release);
    consumer.join();
    uint64_t state = 14695981039346656037ULL;
    book.for_each_order([&](uint32_t id, Side s, int px, uint32_t q) {
        mix(state, id); mix(state, uint64_t(s)); mix(state, uint64_t(px)); mix(state, q);
    });
    const DecodeStats& s = d.st;
    std::printf("mm_orders=%llu mm_shares=%llu mm_position=%d mm_pnl=%.1f mm_killed=%d\n",
                (unsigned long long)mm.st.orders, (unsigned long long)mm.st.shares, mm.position(),
                mm.pnl(), int(mm.st.killed));
    std::printf("applied=%llu state=%016llx trades=%016llx\n", (unsigned long long)applied,
                (unsigned long long)state, (unsigned long long)trades);
    std::printf("skipped=%llu bad_check=%llu bad_field=%llu truncated=%llu gaps=%llu stale=%llu invariants=%s\n",
                (unsigned long long)s.skipped_bytes, (unsigned long long)s.bad_check,
                (unsigned long long)s.bad_field, (unsigned long long)s.truncated,
                (unsigned long long)s.gaps, (unsigned long long)s.stale,
                book.check_invariants() ? "ok" : "BROKEN");
    return read_error || !book.check_invariants();
}

int main(int argc, char** argv) {
    if (argc >= 3 && !std::strcmp(argv[1], "gen"))
        return gen(argv[2], argc > 3 ? std::strtoul(argv[3], nullptr, 10) : 1'000'000,
                   argc > 4 ? std::strtoul(argv[4], nullptr, 10) : 42);
    if (argc >= 3 && !std::strcmp(argv[1], "run"))
        return run(argv[2], argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 0);
    std::puts("usage: replay gen <file> [frames] [seed] | replay run <file> [drop_every_nth]");
    return 1;
}
