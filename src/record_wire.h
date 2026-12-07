#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

constexpr std::array<size_t, 7> widths{1, 2, 2, 4, 4, 8, 8};

inline bool little_endian(size_t encoding) {
    return encoding % 2 == 1;
}

inline uint64_t read_value(const uint8_t* start, size_t encoding, size_t step = 1) {
    const size_t width = widths[encoding];
    uint64_t value = 0;
    for (size_t i = 0; i < width; ++i) {
        const auto shift = little_endian(encoding) ? i : width - 1 - i;
        value |= uint64_t(start[i * step]) << (8 * shift);
    }
    return value;
}

inline void write_value(uint8_t* out, size_t encoding, uint64_t value) {
    const size_t width = widths[encoding];
    for (size_t i = 0; i < width; ++i) {
        const auto shift = little_endian(encoding) ? i : width - 1 - i;
        out[i] = static_cast<uint8_t>(value >> (8 * shift));
    }
}

inline void append_uvarint(std::string& out, uint64_t value) {
    while (value >= 128) {
        out.push_back(static_cast<char>((value & 127) | 128));
        value >>= 7;
    }
    out.push_back(static_cast<char>(value));
}

inline bool take_uvarint(std::string_view& source, uint64_t& value) {
    value = 0;
    for (unsigned shift = 0; shift <= 63 && !source.empty(); shift += 7) {
        const auto byte = static_cast<uint8_t>(source.front());
        source.remove_prefix(1);
        if (shift == 63 && byte > 1) return false;
        value |= uint64_t(byte & 127) << shift;
        if (byte < 128) return true;
    }
    return false;
}
