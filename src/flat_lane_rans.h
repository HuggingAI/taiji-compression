#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

inline void flat_rans_cdf(const uint32_t* freq, unsigned count, uint32_t* cdf) {
    constexpr uint32_t scale = 1u << 24;
    float total = 0;
    for (unsigned i = 0; i < count; ++i) total += static_cast<float>(freq[i]);
    const float multiplier = static_cast<float>(scale - count) / total;
    float prefix = 0;
    for (unsigned i = 0; i < count; ++i) {
        cdf[i] = static_cast<uint32_t>(prefix * multiplier) + i;
        prefix += static_cast<float>(freq[i]);
    }
    cdf[count] = scale;
}

// The constriction default rANS stream uses 32-bit words and 24-bit probabilities.
class FlatRansReader {
    static constexpr unsigned precision = 24, lookup_bits = 12;
    static constexpr uint32_t scale = 1u << precision;
    std::array<uint8_t, 256> symbols;
    std::array<uint32_t, 256> freq;
    std::array<uint32_t, 257> cdf;
    std::array<uint8_t, 1u << lookup_bits> first;
    const uint8_t* data;
    size_t pos, bytes;
    uint64_t state;

    uint32_t pop_word() {
        bytes -= 4;
        return uint32_t(data[bytes]) | (uint32_t(data[bytes + 1]) << 8) |
               (uint32_t(data[bytes + 2]) << 16) | (uint32_t(data[bytes + 3]) << 24);
    }

public:
    bool init(const uint8_t* input, size_t n, size_t size) {
        data = input;
        bytes = n;
        if (bytes < 32 || size == 0 || size > (32u << 20)) return false;
        unsigned count = 0;
        for (unsigned i = 0; i < 256; ++i) {
            if (data[i / 8] & (1u << (i % 8))) symbols[count++] = static_cast<uint8_t>(i);
        }
        if (count < 2) return false;
        pos = 32;
        size_t remaining = size;
        for (unsigned i = 0; i + 1 < count; ++i) {
            uint32_t n = 0;
            for (unsigned shift = 0;; shift += 7) {
                if (pos >= bytes || shift > 21) return false;
                uint8_t byte = data[pos++];
                n |= uint32_t(byte & 127) << shift;
                if (!(byte & 128)) break;
            }
            if (n == 0 || n >= remaining) return false;
            remaining -= n;
            freq[i] = n;
        }
        freq[count - 1] = static_cast<uint32_t>(remaining);
        flat_rans_cdf(freq.data(), count, cdf.data());
        for (unsigned i = 0; i < count; ++i) {
            if (cdf[i + 1] <= cdf[i]) return false;
            freq[i] = cdf[i + 1] - cdf[i];
        }
        unsigned rank = 0;
        for (unsigned bucket = 0; bucket < first.size(); ++bucket) {
            uint32_t low = bucket << (precision - lookup_bits);
            while (cdf[rank + 1] <= low) ++rank;
            first[bucket] = static_cast<uint8_t>(rank);
        }
        if ((bytes - pos) % 4) return false;
        state = 0;
        if (bytes > pos) {
            state = pop_word();
            if (state == 0) return false;
            if (bytes > pos) state = (state << 32) | pop_word();
        }
        return true;
    }

    uint8_t next() {
        uint32_t q = static_cast<uint32_t>(state) & (scale - 1);
        unsigned r = first[q >> (precision - lookup_bits)];
        while (q >= cdf[r + 1]) ++r;
        state = (state >> precision) * freq[r] + (q - cdf[r]);
        if (state < (uint64_t{1} << 32) && bytes > pos) state = (state << 32) | pop_word();
        return symbols[r];
    }

    bool done() const { return state == 0 && bytes == pos; }
};
