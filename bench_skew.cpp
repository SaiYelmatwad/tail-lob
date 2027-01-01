#include <chrono>
#include <cstdio>
#include "market_maker.hpp"
int main() {
    static SkewLut lut(500);
    auto run = [](const char* name, auto f) {
        volatile unsigned seed = 1;
        unsigned x = seed; double sum = 0; const int n = 50'000'000;
        const auto a = std::chrono::steady_clock::now();
        for (int i = 0; i < n; ++i) { x = x * 1664525u + 1013904223u; sum += f(int((x >> 16) % 1001) - 500); }
        const auto b = std::chrono::steady_clock::now();
        volatile double sink = sum; (void)sink;
        std::printf("%s %.2f ns/call\n", name, std::chrono::duration<double, std::nano>(b - a).count() / n);
    };
    run("tanh", [](int p) { return 2.0 * std::tanh(2.0 * p / 500); });
    run("lut ", [&](int p) { return lut(p); });
}
