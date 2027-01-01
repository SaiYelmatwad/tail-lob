#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include "order_book.hpp"
static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "wire format is little-endian");

// 24-byte frame: magic type side tif | seq u32 | id u32 | price i32 | qty u32 | check u32
// Trade is an informational print (like ITCH 'P'): logged, never changes the book.
enum class Type : uint8_t { Add = 'A', Cancel = 'X', Modify = 'M', Trade = 'P',
                          SnapBegin = 'B', SnapOrder = 'S', SnapEnd = 'E' };
struct WireMsg { Type type; Side side; Tif tif; uint32_t seq, id; int32_t price; uint32_t qty; };
constexpr std::size_t kFrame = 24;
constexpr uint8_t kMagic = 0xB5;

inline uint32_t frame_check(const uint8_t* p) {  // FNV-1a: catches corruption, not tampering
    uint32_t h = 2166136261u;
    for (std::size_t i = 0; i < kFrame - 4; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}
inline void encode(const WireMsg& m, uint8_t* p) {
    p[0] = kMagic; p[1] = uint8_t(m.type); p[2] = uint8_t(m.side); p[3] = uint8_t(m.tif);
    std::memcpy(p + 4, &m.seq, 4); std::memcpy(p + 8, &m.id, 4);
    std::memcpy(p + 12, &m.price, 4); std::memcpy(p + 16, &m.qty, 4);
    const uint32_t c = frame_check(p);
    std::memcpy(p + 20, &c, 4);
}

struct DecodeStats {
    uint64_t ok = 0, skipped_bytes = 0, bad_check = 0, bad_field = 0, truncated = 0,
             gaps = 0, stale = 0;
};
class Decoder {
    uint32_t next_ = 1;
public:
    DecodeStats st;
    // Reads in place (no heap, no staging buffer). Returns bytes consumed; the
    // caller keeps the unconsumed tail and prepends it to the next read.
    template <class F>
    std::size_t decode(const uint8_t* p, std::size_t n, F&& on_msg) {
        std::size_t i = 0;
        while (n - i >= kFrame) {
            const uint8_t* f = p + i;
            if (f[0] != kMagic) { ++i; ++st.skipped_bytes; continue; }
            uint32_t check;
            std::memcpy(&check, f + 20, 4);
            if (check != frame_check(f)) { ++i; ++st.bad_check; continue; }  // resync bytewise
            i += kFrame;
            const Type t = Type(f[1]);
            if ((t != Type::Add && t != Type::Cancel && t != Type::Modify && t != Type::Trade &&
                 t != Type::SnapBegin && t != Type::SnapOrder && t != Type::SnapEnd) ||
                f[2] > 1 || f[3] > 1) { ++st.bad_field; continue; }
            WireMsg m{t, Side(f[2]), Tif(f[3]), 0, 0, 0, 0};
            std::memcpy(&m.seq, f + 4, 4); std::memcpy(&m.id, f + 8, 4);
            std::memcpy(&m.price, f + 12, 4); std::memcpy(&m.qty, f + 16, 4);
            if (m.seq < next_) { ++st.stale; continue; }
            if (m.seq > next_) ++st.gaps;
            next_ = m.seq + 1;
            ++st.ok;
            on_msg(m);
        }
        return i;
    }
    void end_of_stream(std::size_t leftover) { if (leftover) ++st.truncated; }
};
