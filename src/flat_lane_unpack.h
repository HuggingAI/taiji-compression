#pragma once

#include <zlib.h>

#include "flat_lane_rans.h"
#include <algorithm>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

namespace taiji::flat {
using Bytes = std::span<const uint8_t>;
using Mutable = std::span<uint8_t>;

inline void require(bool valid) {
    if (!valid) throw std::invalid_argument("invalid flat weight archive");
}

inline uint32_t le32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

inline uint64_t le64(const uint8_t* p) {
    return uint64_t(le32(p)) | (uint64_t(le32(p + 4)) << 32);
}

inline Bytes blob(Bytes& stream) {
    uint64_t n = 0;
    for (unsigned shift = 0;; shift += 7) {
        require(!stream.empty() && shift <= 56);
        uint8_t b = stream.front();
        stream = stream.subspan(1);
        n |= uint64_t(b & 127) << shift;
        if (!(b & 128)) break;
    }
    require(n <= stream.size());
    Bytes value = stream.first(n);
    stream = stream.subspan(n);
    return value;
}

struct Block {
    size_t size;
    unsigned width, shift;
    uint32_t crc;
    std::array<Bytes, 8> lanes;
};

struct EntropyLane {
    Bytes payload;
    Mutable out;
};

template<size_t N>
inline void entropy_batch(const EntropyLane* tasks, bool interleave) {
    std::array<FlatRansReader, N> readers;
    size_t shared = tasks[0].out.size();
    for (size_t j = 0; j < N; ++j) {
        const auto& lane = tasks[j];
        require(readers[j].init(lane.payload.data(), lane.payload.size(), lane.out.size()));
        shared = std::min(shared, lane.out.size());
    }
    if (!interleave) shared = 0;
    for (size_t i = 0; i < shared; ++i) {
        for (size_t j = 0; j < N; ++j) tasks[j].out[i] = readers[j].next();
    }
    for (size_t j = 0; j < N; ++j) {
        for (size_t i = shared; i < tasks[j].out.size(); ++i) tasks[j].out[i] = readers[j].next();
        require(readers[j].done());
    }
}

template<size_t Width>
inline void weave(const std::array<Bytes, 8>& lanes, Mutable dest) {
    size_t rows = dest.size() / Width;
    for (size_t r = 0; r < rows; ++r)
        for (size_t j = 0; j < Width; ++j) dest[r*Width+j] = lanes[j][r];
    for (size_t j = 0; j < dest.size() % Width; ++j) dest[rows*Width+j] = lanes[j][rows];
}

inline void decode_piece(Bytes packet, Mutable out) {
    require(!packet.empty());
    auto payload = packet.subspan(1);
    switch (packet.front()) {
        case 0:
            require(payload.size() == out.size());
            std::copy(payload.begin(), payload.end(), out.begin());
            break;
        case 1: {
            EntropyLane lane{payload, out};
            entropy_batch<1>(&lane, false);
            break;
        }
        case 2:
            require(payload.size() == 1);
            std::fill(out.begin(), out.end(), payload[0]);
            break;
        default: require(false);
    }
}

inline void decode_region(Bytes packet, Mutable out) {
    auto src = packet.subspan(1);
    if (packet.front() == 4) {
        size_t offset = 0;
        for (size_t k = 0; k < 4; ++k) {
            size_t n = out.size() / 4 + (k < out.size() % 4);
            decode_piece(blob(src), out.subspan(offset, n));
            offset += n;
        }
        require(src.empty());
        return;
    }
    constexpr size_t tile = 256;
    size_t n = out.size() / tile;
    require(packet.front() == 6 && n >= 4);
    std::vector<uint8_t> tags(n);
    decode_piece(blob(src), tags);
    std::array<size_t, 4> counts{}, offsets{};
    for (auto tag : tags) {
        require(tag < 4);
        counts[tag] += tile;
    }
    auto data = std::make_unique_for_overwrite<uint8_t[]>(n * tile);
    size_t pos = 0;
    for (size_t k = 0; k < 4; ++k) {
        offsets[k] = pos;
        decode_piece(blob(src), Mutable(data.get() + pos, counts[k]));
        pos += counts[k];
    }
    require(src.size() == out.size() % tile);
    for (size_t i = 0; i < n; ++i) {
        auto& offset = offsets[tags[i]];
        std::memcpy(out.data() + i*tile, data.get() + offset, tile);
        offset += tile;
    }
    std::copy(src.begin(), src.end(), out.begin() + n*tile);
}

inline void decode_group(std::span<const Block> blocks, Mutable out, bool interleave, uLong& crc) {
    std::array<std::array<Bytes, 8>, 4> lanes;
    std::vector<std::unique_ptr<uint8_t[]>> buffers;
    std::vector<EntropyLane> tasks;
    for (size_t i = 0; i < blocks.size(); ++i) {
        auto& b = blocks[i];
        for (unsigned j = 0; j < b.width; ++j) {
            size_t n = (b.size + b.width - 1 - j) / b.width;
            auto payload = b.lanes[j].subspan(1);
            if (b.lanes[j][0] == 0) {
                require(payload.size() == n);
                lanes[i][j] = payload;
                continue;
            }
            auto& buffer = buffers.emplace_back(std::make_unique_for_overwrite<uint8_t[]>(n));
            Mutable dst(buffer.get(), n);
            lanes[i][j] = dst;
            if (b.lanes[j][0] == 2) {
                require(payload.size() == 1);
                std::fill(dst.begin(), dst.end(), payload[0]);
            } else if (b.lanes[j][0] >= 4) {
                decode_region(b.lanes[j], dst);
            } else {
                require(b.lanes[j][0] == 1);
                tasks.push_back({payload, dst});
            }
        }
    }
    size_t t = 0;
    for (; t + 4 <= tasks.size(); t += 4) entropy_batch<4>(&tasks[t], interleave);
    switch (tasks.size() - t) {
        case 3: entropy_batch<3>(&tasks[t], interleave); break;
        case 2: entropy_batch<2>(&tasks[t], interleave); break;
        case 1: entropy_batch<1>(&tasks[t], interleave); break;
    }
    for (size_t i = 0; i < blocks.size(); ++i) {
        const auto& b = blocks[i];
        Mutable dest = out.first(b.size);
        switch (b.width) {
            case 2: weave<2>(lanes[i], dest); break;
            case 4: weave<4>(lanes[i], dest); break;
            case 8: weave<8>(lanes[i], dest); break;
        }
        if (b.shift) {
            const uint8_t last = dest.back();
            for (size_t n = b.size - 1; n > 0; --n)
                dest[n] = uint8_t((dest[n] << b.shift) | (dest[n-1] >> (8-b.shift)));
            dest[0] = uint8_t((dest[0] << b.shift) | (last >> (8-b.shift)));
        }
        require(crc32(0, dest.data(), b.size) == b.crc);
        crc = crc32_combine(crc, b.crc, b.size);
        out = out.subspan(b.size);
    }
}

inline bool parse_block(Bytes part, Block& b, uint64_t remaining) {
    if (part.size() < 4) return false;
    bool region = !memcmp(part.data(), "TRG1", 4);
    if (!region && memcmp(part.data(), "TPL1", 4)) return false;
    require(part.size() >= 19);
    auto width = part[4], shift = part[5], pivot = part[6];
    auto n = le64(part.data() + 7);
    require((width == 2 || width == 4 || width == 8) && shift < 8 && pivot < width);
    require(n && n <= (32u << 20) && n <= remaining);
    b = Block{size_t(n), width, shift, le32(part.data()+15), {}};
    part = part.subspan(19);
    for (unsigned k = 0; k < width; ++k) {
        auto lane = blob(part);
        require(!lane.empty());
        if (region) {
            if (lane[0] == 5) return false;
            require(lane[0] <= 2 || lane[0] == 4 || lane[0] == 6);
        } else {
            if (lane[0] == 3) return false;
            require(lane[0] <= 2);
        }
        unsigned j = k == 0 ? pivot : (k <= pivot ? k - 1 : k);
        b.lanes[j] = lane;
    }
    require(part.empty());
    return true;
}

}  // namespace taiji::flat
