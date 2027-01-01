#include <cassert>
#include <cstdio>
#include <random>
#include <vector>
#include "protocol.hpp"
int main() {
    std::vector<uint8_t> buf(3 * kFrame);
    for (uint32_t i = 0; i < 3; ++i)
        encode({Type::Add, Side::Buy, Tif::Gtc, i + 1, i, 100, 5}, &buf[i * kFrame]);
    {   // every split point decodes all three frames exactly once
        for (std::size_t cut = 0; cut <= buf.size(); ++cut) {
            Decoder d; int got = 0; auto f = [&](const WireMsg&) { ++got; };
            const std::size_t used = d.decode(buf.data(), cut, f);
            d.decode(buf.data() + used, buf.size() - used, f);
            assert(got == 3 && d.st.gaps == 0);
        }
    }
    {   // corruption and truncation are counted, later frames survive
        auto bad = buf; bad[kFrame + 9] ^= 1;
        Decoder d; int got = 0;
        const std::size_t n = bad.size() - 1, used = d.decode(bad.data(), n, [&](const WireMsg&) { ++got; });
        d.end_of_stream(n - used);
        assert(got == 1 && d.st.bad_check >= 1 && d.st.truncated == 1);
    }
    std::mt19937 rng(1);  // random garbage must never read out of bounds
    for (int i = 0; i < 20000; ++i) {
        std::vector<uint8_t> junk(rng() % 200);
        for (auto& b : junk) b = rng() % 4 ? uint8_t(rng()) : kMagic;
        Decoder d;
        assert(d.decode(junk.data(), junk.size(), [](const WireMsg&) {}) <= junk.size());
    }
    std::puts("Protocol tests passed");
}
