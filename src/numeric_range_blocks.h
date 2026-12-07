#pragma once

#include "range_frame.h"
#include "flat_lane_pack.h"
#include "flat_lane_unpack.h"

#include <cmath>

namespace taiji::numeric {
using flat::Bytes;
using Buffer = std::vector<uint8_t>;
using Counts = std::array<uint32_t, 256>;
constexpr size_t window = 32u << 10, piece_size = 1u << 20, max_size = 32u << 20;
constexpr auto range_tag = range_frame_tag();

struct Layout {
    unsigned width = 1, shift = 0;
};

inline uint8_t rotated(Bytes bytes, size_t pos, unsigned shift) {
    return uint8_t((bytes[pos] >> shift) |
                   (bytes[pos + 1 == bytes.size() ? 0 : pos + 1] << (8 - shift)));
}

inline Layout discover(Bytes raw) {
    size_t n = std::min<size_t>(4096, raw.size() / 64 * 8);
    Layout best;
    if (!n) return best;
    double best_bits = 0;
    for (unsigned shift = 0; shift < 8; ++shift) {
        std::array<std::array<Counts, 8>, 2> hist{};
        for (size_t i = 0; i < 8; ++i) {
            auto part = raw.subspan(((raw.size() - n) / 8 * i / 7) * 8, n);
            for (size_t j = 0; j < n; ++j) ++hist[i % 2][j % 8][rotated(part, j, shift)];
        }
        for (unsigned width = shift ? 2 : 1; width <= 8; width *= 2) {
            double length = n * 4 / width, cost = 0;
            bool coded = false;
            for (unsigned i = 0; i < width; ++i) {
                double bits = 0;
                for (unsigned s = 0; s < 256; ++s) {
                    unsigned train = 0, check = 0;
                    for (unsigned j = i; j < 8; j += width) {
                        train += hist[0][j][s];
                        check += hist[1][j][s];
                    }
                    if (check) bits += check * std::log2((length + 128) / (train + 0.5));
                }
                coded |= bits < 8 * length;
                cost += std::min(bits, 8 * length);
            }
            constexpr unsigned header_bits = 8 * 23;
            if (width == 1) best_bits = cost;
            else if (coded && cost + header_bits < best_bits) {
                best = {width, shift};
                best_bits = cost + header_bits;
            }
        }
    }
    return best;
}

inline void varint(Buffer& out, size_t n) {
    while (n >= 128) {
        out.push_back(uint8_t(n) | 128);
        n >>= 7;
    }
    out.push_back(uint8_t(n));
}

inline void append_blob(Buffer& out, Bytes part) {
    varint(out, part.size());
    out.insert(out.end(), part.begin(), part.end());
}

inline void append_size_crc(Buffer& out, Bytes raw) {
    for (unsigned i = 0; i < 8; ++i) out.push_back(uint8_t(uint64_t(raw.size()) >> (8*i)));
    flat::append_word(out, crc32(0, raw.data(), raw.size()));
}

inline double entropy(const Counts& counts, size_t n) {
    double bits = 0;
    for (auto count : counts)
        if (count) bits += count * std::log2(double(n) / count);
    return bits;
}

inline Buffer symbols(Bytes lane, const Counts& counts, double bits) {
    Buffer coded(33);
    coded[0] = 1;
    unsigned last = 0, used = 0;
    for (unsigned s = 0; s < 256; ++s) {
        if (!counts[s]) continue;
        coded[1 + s/8] |= uint8_t(1u << (s%8));
        if (used++) varint(coded, counts[last]);
        last = s;
    }
    if (used == 1 && lane.size() > 1) return {2, uint8_t(last)};
    if (used > 1 && bits / 8 + coded.size() - 1 < lane.size()) {
        auto words = flat::encode<true>(lane.data(), lane.size(), counts.data());
        if (coded.size() + words.size() < 1 + lane.size()) {
            coded.insert(coded.end(), words.begin(), words.end());
            return coded;
        }
    }
    Buffer literal{0};
    literal.insert(literal.end(), lane.begin(), lane.end());
    return literal;
}

inline Buffer numeric_piece(Bytes raw, Layout layout) {
    std::array<Buffer, 8> lanes;
    std::array<Counts, 8> hist{};
    std::array<double, 8> bits{};
    unsigned width = layout.width, pivot = 0;
    double minimum = std::numeric_limits<double>::infinity();
    for (unsigned j = 0; j < width; ++j) {
        auto& lane = lanes[j];
        lane.reserve((raw.size() + width - 1 - j) / width);
        for (size_t i = j; i < raw.size(); i += width) {
            auto symbol = rotated(raw, i, layout.shift);
            lane.push_back(symbol);
            ++hist[j][symbol];
        }
        bits[j] = entropy(hist[j], lane.size());
        double rate = bits[j] / std::max<size_t>(1, lane.size());
        if (rate < minimum) {
            pivot = j;
            minimum = rate;
        }
    }
    Buffer out{'T','P','L','1', uint8_t(width), uint8_t(layout.shift), uint8_t(pivot)};
    append_size_crc(out, raw);
    for (unsigned k = 0; k < width; ++k) {
        unsigned j = k == 0 ? pivot : (k <= pivot ? k - 1 : k);
        append_blob(out, symbols(lanes[j], hist[j], bits[j]));
    }
    return out;
}

inline Buffer nested_general(Bytes raw) {
    auto frame = exchange_range_bytes(raw);
    uint32_t size = range_tag.size() + frame.size();
    Buffer out{'T','J','S',1, uint8_t(size >> 24), uint8_t(size >> 16), uint8_t(size >> 8), uint8_t(size)};
    out.insert(out.end(), range_tag.begin(), range_tag.end());
    out.insert(out.end(), frame.begin(), frame.end());
    out.insert(out.end(), 4, 0);
    return out;
}

inline bool order_matters(Bytes sample, unsigned width, size_t original, Buffer& scratch) {
    size_t rows = sample.size() / width;
    Buffer permuted(sample.size());
    for (bool reverse_bits : {true, false}) {
        for (size_t i = 0; i < rows; ++i) {
            size_t index = i * 0x9e37u & (rows - 1);
            if (reverse_bits) {
                index = 0;
                for (size_t bit = 1; bit < rows; bit <<= 1)
                    index = (index << 1) | ((i & bit) != 0);
            }
            std::memcpy(permuted.data() + i * width, sample.data() + index * width, width);
        }
        uLongf size = scratch.size();
        if (compress2(scratch.data(), &size, permuted.data(), permuted.size(), Z_BEST_SPEED) != Z_OK)
            throw std::runtime_error("permuted sample compression failed");
        if (size <= original) return false;
    }
    return true;
}

inline bool prefer_numeric(Bytes raw) {
    if (raw.size() < 4 * window) return false;
    for (size_t third : {1u, 2u}) {
        auto sample = raw.subspan(((raw.size() - window) * third / 3) & ~size_t(7), window);
        auto layout = discover(sample);
        if (layout.width == 1) return false;
        auto piece = numeric_piece(sample, layout);
        Buffer prefix;
        varint(prefix, piece.size());
        uLongf general_bytes = compressBound(sample.size());
        Buffer scratch(general_bytes);
        if (compress2(scratch.data(), &general_bytes, sample.data(), sample.size(), Z_BEST_SPEED) != Z_OK)
            throw std::runtime_error("sample compression failed");
        if (16 + prefix.size() + piece.size() >= general_bytes) return false;
        if (order_matters(sample, layout.width, general_bytes, scratch) &&
            16 + prefix.size() + piece.size() >= range_tag.size() + exchange_range_bytes(sample).size())
            return false;
    }
    return true;
}

inline Buffer pack(Bytes raw) {
    Buffer out{'T','L','B','1'};
    append_size_crc(out, raw);
    while (!raw.empty()) {
        auto part = raw.first(std::min(piece_size, raw.size()));
        auto layout = discover(part);
        append_blob(out, layout.width == 1 ? nested_general(part) : numeric_piece(part, layout));
        raw = raw.subspan(part.size());
    }
    return out;
}

inline Buffer unpack(Bytes packet) {
    flat::require(packet.size() >= 16);
    uint64_t total = flat::le64(packet.data() + 4);
    flat::require(total && total <= max_size);
    uint32_t expected = flat::le32(packet.data() + 12);
    packet = packet.subspan(16);
    Buffer restored(total);
    flat::Mutable out = restored;
    uLong crc = 0;
    while (!packet.empty()) {
        auto part = flat::blob(packet);
        flat::Block b{};
        if (flat::parse_block(part, b, out.size())) {
            flat::decode_group(std::span(&b, 1), out, true, crc);
            out = out.subspan(b.size);
            continue;
        }
        flat::require(part.size() >= 12 + range_tag.size() + 8 && !std::memcmp(part.data(), "TJS\1", 4) &&
                      RangeState::read_word(part.data() + 4) == part.size() - 12 &&
                      RangeState::read_word(part.data() + part.size() - 4) == 0 &&
                      std::equal(range_tag.begin(), range_tag.end(), part.begin() + 8));
        auto body = part.subspan(8 + range_tag.size(), part.size() - 12 - range_tag.size());
        size_t n = RangeState::read_word(body.data());
        flat::require(n && n <= out.size());
        auto general = exchange_range_bytes<false>(body);
        flat::require(general.size() == n);
        std::copy(general.begin(), general.end(), out.begin());
        crc = crc32(crc, general.data(), n);
        out = out.subspan(n);
    }
    flat::require(out.empty() && crc == expected);
    return restored;
}
}  // namespace taiji::numeric
