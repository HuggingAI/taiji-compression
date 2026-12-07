#pragma once

#include "range_probability_cost.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

struct RangeTicketQuote {
  explicit RangeTicketQuote(size_t size) : boundaries(size + 1, UINT64_MAX) { boundaries[0] = 0; }

  void record(size_t end, double information) {
    boundaries[end] = std::llround(256.0 * information);
  }

  uint64_t enclosed(size_t begin, size_t end) const {
    while (begin < end && boundaries[begin] == UINT64_MAX) ++begin;
    while (end > begin && boundaries[end] == UINT64_MAX) --end;
    return begin < end ? boundaries[end] - boundaries[begin] : 0;
  }

 private:
  std::vector<uint64_t> boundaries;
};

template<int mode, unsigned history_bits>
struct RangeCopyTicket {
  static_assert(1 <= mode && mode <= 4 && history_bits == 20);
  static constexpr size_t limit = (1U << history_bits) - 64;
  static constexpr size_t recent_count = mode == 2 || mode == 3 ? 32 : 64;

  struct Copy { size_t length = 0, distance = 0, rank = 0; };

  RangeTicketQuote* study = nullptr;
  const RangeTicketQuote* prices = nullptr;

  void remember(uint32_t history, size_t end) {
    if (end < 4) return;
    auto& bank = banks[history >> 24];
    const uint32_t start = end - 3;
    bank.recent[bank.cursor++ & (recent_count - 1)] = start;
    if constexpr (recent_count == 32) {
      const auto fingerprint = (history ^ (history >> 13)) * 0x7feb352dU;
      bank.spread[fingerprint >> 27] = start;
    }
  }

  template<bool writing, typename Bit>
  Copy exchange(uint8_t anchor, size_t end, const uint8_t* continuation, size_t left, Bit bit) {
    if (left < 3) return {};
    auto& bank = banks[anchor];
    if (!distance(bank, end, 0)) return {};
    const size_t length_limit = std::min<size_t>(left, 31);
    Copy copy;
    if constexpr (writing) {
      for (size_t rank = 0; rank < 64 && copy.length < length_limit; ++rank) {
        const size_t offset = distance(bank, end, rank);
        if (!offset) continue;
        const uint8_t* previous = continuation - offset;
        size_t length = 0;
        while (length < length_limit && continuation[length] == previous[length]) ++length;
        if (length > copy.length) copy = {length, offset, rank};
      }
    }
    auto& flag = flags[anchor + 256 * (bank.cursor >= 8)];
    bool send = writing && copy.length >= 3;
    if constexpr (mode == 4 && writing) {
      if (send) {
        const int price = bit_cost(flag ? flag : 192, 1) + tree_cost<5>(lengths, copy.length - 3)
                        + tree_cost<6>(ranks, copy.rank);
        send = prices->enclosed(end, end + copy.length) >= static_cast<uint64_t>(price + 256);
      }
    }
    if (!symbol(flag, 192, send, bit)) return {};
    const auto encoded_length = writing ? copy.length - 3 : 0;
    copy.length = tree<5>(lengths, encoded_length, bit) + 3;
    if constexpr (mode == 3) {
      size_t offset = 0;
      for (int k = history_bits - 1; k >= 0; --k)
        offset = (offset << 1) | bit(2048, (copy.distance >> k) & 1);
      copy.distance = offset;
    } else {
      copy.rank = tree<6>(ranks, copy.rank, bit);
      copy.distance = distance(bank, end, copy.rank);
    }
    if (copy.length > length_limit || copy.distance < 3 || copy.distance >= limit || copy.distance >= end)
      throw std::runtime_error("invalid history ticket");
    return copy;
  }

 private:
  struct Bank {
    std::array<uint32_t, recent_count> recent{};
    std::array<uint32_t, recent_count == 32 ? 32 : 0> spread{};
    uint32_t cursor = 0;
  };
  std::array<Bank, 256> banks{};
  std::array<uint16_t, 512> flags{};
  std::array<uint16_t, 32> lengths{};
  std::array<uint16_t, 64> ranks{};

  static size_t distance(const Bank& bank, size_t end, size_t rank) {
    size_t stamp = 0;
    if (rank < recent_count) {
      if (rank >= bank.cursor) return 0;
      stamp = bank.recent[(bank.cursor - rank - 1) & (recent_count - 1)];
    } else if constexpr (recent_count == 32) {
      stamp = bank.spread[rank - recent_count];
    }
    return stamp && end - stamp < limit ? end - stamp : 0;
  }

  template<typename Bit>
  static int symbol(uint16_t& state, int prior, int actual, Bit bit) {
    const int p = state ? state : prior;
    const int chosen = bit(p, actual);
    state = p + (chosen ? (4095 - p + 15) >> 4 : -((p - 1 + 15) >> 4));
    return chosen;
  }

  template<int width, typename Bit>
  static size_t tree(std::array<uint16_t, 1U << width>& model, size_t value, Bit bit) {
    size_t node = 1;
    for (int k = width - 1; k >= 0; --k)
      node = (node << 1) | symbol(model[node], 2048, (value >> k) & 1, bit);
    return node - (1U << width);
  }

  static int bit_cost(int chance, int bit) {
    return range_mass_cost_q8(static_cast<uint32_t>(bit ? chance : 4096 - chance) << 12);
  }

  template<int width>
  static int tree_cost(const std::array<uint16_t, 1U << width>& model, size_t value) {
    size_t node = 1;
    int cost = 0;
    for (int k = width - 1; k >= 0; --k) {
      const int bit = (value >> k) & 1;
      cost += bit_cost(model[node] ? model[node] : 2048, bit);
      node = (node << 1) | bit;
    }
    return cost;
  }
};
