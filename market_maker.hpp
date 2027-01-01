#pragma once
#include <array>
#include <cmath>

// Ideas (microprice, volatility spread, inventory skew) follow standard
// market-making practice, as described in fabianbaiertum/Optiver-Hackathon-TUM.
struct Quote { int bid, ask; };
constexpr int kMaxLimit = 4096;

// skew = 2 * tanh(2 * position / limit), precomputed for every integer position.
class SkewLut {
    std::array<double, 2 * kMaxLimit + 1> t_{};
    int limit_;
public:
    explicit SkewLut(int limit) : limit_(limit < 1 ? 1 : limit > kMaxLimit ? kMaxLimit : limit) {
        for (int p = -limit_; p <= limit_; ++p)
            t_[p + kMaxLimit] = 2.0 * std::tanh(2.0 * p / limit_);
    }
    double operator()(int pos) const {  // clamps outside [-limit, limit]
        pos = pos < -limit_ ? -limit_ : pos > limit_ ? limit_ : pos;
        return t_[pos + kMaxLimit];
    }
};

// Prices in ticks; bid_qty + ask_qty must be positive.
inline Quote make_quote(int bid, int ask, double bid_qty, double ask_qty,
                        double half_spread, double skew) {
    const double micro = (bid * ask_qty + ask * bid_qty) / (bid_qty + ask_qty);
    return {int(std::floor(micro - half_spread - skew)),
            int(std::ceil(micro + half_spread - skew))};
}
