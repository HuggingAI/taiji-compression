#pragma once

#include "flat_lane_rans.h"
#include <cstring>
#include <stdexcept>
#include <vector>

namespace taiji::flat {
struct Range {
    uint32_t start = 0, size = 0;
    uint64_t reciprocal = 0;
};

inline void append_word(std::vector<uint8_t>& out, uint32_t word) {
    for (unsigned i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(word >> (8 * i)));
}

template<bool Multiply>
std::vector<uint8_t> encode(const uint8_t* data, size_t length, const void* histogram) {
    std::array<uint32_t, 256> counts, freq;
    std::array<uint32_t, 257> cdf;
    std::memcpy(counts.data(), histogram, sizeof(counts));
    unsigned used = 0;
    uint64_t sum = 0;
    for (uint32_t n : counts) {
        if (n) freq[used++] = n;
        sum += n;
    }
    if (sum != length || used < 2) throw std::invalid_argument("invalid symbol counts");
    flat_rans_cdf(freq.data(), used, cdf.data());
    std::array<Range, 256> ranges{};
    unsigned rank = 0;
    for (unsigned s = 0; s < counts.size(); ++s) {
        if (!counts[s]) continue;
        auto& r = ranges[s];
        r.start = cdf[rank];
        r.size = cdf[rank+1] - r.start;
        if (!r.size) throw std::invalid_argument("empty symbol range");
        if constexpr (Multiply) {
            // With floor(2^64 / size), the high product is exact or one below the quotient.
            if (r.size > 1) r.reciprocal = static_cast<uint64_t>((__uint128_t{1} << 64) / r.size);
        }
        ++rank;
    }
    std::vector<uint8_t> out;
    out.reserve(length + 8);
    uint64_t state = 0;
    for (size_t i = length; i > 0; --i) {
        const auto& r = ranges[data[i-1]];
        if (!r.size) throw std::invalid_argument("symbol absent from histogram");
        if ((state >> (64 - 24)) >= r.size) {
            append_word(out, static_cast<uint32_t>(state));
            state >>= 32;
        }
        uint64_t quotient, remainder;
        if constexpr (Multiply) {
            quotient = r.size == 1 ? state : static_cast<uint64_t>((__uint128_t{state} * r.reciprocal) >> 64);
            remainder = state - quotient * r.size;
            if (remainder >= r.size) {
                ++quotient;
                remainder -= r.size;
            }
        } else {
            quotient = state / r.size;
            remainder = state % r.size;
        }
        state = (quotient << 24) + remainder + r.start;
    }
    while (state) {
        append_word(out, static_cast<uint32_t>(state));
        state >>= 32;
    }
    return out;
}

}  // namespace taiji::flat
