#pragma once

#include "range_probability_cost.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>

inline constexpr std::array<size_t, 8> history_span_widths{16, 32, 48, 64, 96, 128, 192, 256};

inline uint16_t patch_adapt(int p, bool one) {
  return p + (one ? (4095 - p + 15) >> 4 : -((p - 1 + 15) >> 4));
}

inline size_t patch_context(int prefix, size_t distance) {
  return (prefix >= 16) + (prefix >= 32) + 3 * (distance < 32) + 6 * (distance >= 4096);
}

inline uint64_t patch_bit_cost(int chance, bool one) {
  return range_mass_cost_q8(static_cast<uint32_t>(one ? chance : 4096 - chance) << 12);
}

template<typename Bit>
uint8_t patch_bypass(Bit bit, uint8_t value, int bits) {
  uint8_t decoded = 0;
  for (int shift = bits - 1; shift >= 0; --shift)
    decoded = (decoded << 1) | bit(2048, (value >> shift) & 1);
  return decoded;
}

template<int width, int bias_top = 0>
struct RangePatchTree {
  template<typename Bit>
  uint8_t exchange(uint8_t value, Bit bit) {
    return walk(value, [&](size_t node, int shift, int actual) {
      const int p = chance(node, shift);
      const auto result = bit(p, actual);
      model[node] = patch_adapt(p, result);
      return result;
    });
  }

  int cost(uint8_t value) const {
    int q8 = 0;
    walk(value, [&](size_t node, int shift, int actual) {
      const int p = chance(node, shift);
      q8 += range_mass_cost_q8(static_cast<uint32_t>(actual ? p : 4096 - p) << 12);
      return actual;
    });
    return q8;
  }

 private:
  std::array<uint16_t, 1U << width> model{};

  int chance(size_t node, int shift) const {
    return model[node] ? model[node] : (shift >= width - bias_top ? 512 : 2048);
  }

  template<typename Step>
  static uint8_t walk(uint8_t value, Step step) {
    size_t node = 1;
    for (int shift = width - 1; shift >= 0; --shift) {
      const int choice = step(node, shift, (value >> shift) & 1);
      node = (node << 1) | choice;
    }
    return node - (1U << width);
  }
};

template<int max_edits, int coding = 0>
struct RangePatchTile {
  static_assert(max_edits == 0 || max_edits == 2);
  static_assert(0 <= coding && coding <= 3 && (max_edits == 2 || !coding));
  static constexpr size_t width = 32;

  struct Edit { uint8_t index, delta; };
  struct Tile {
    static constexpr auto span = width;
    std::array<Edit, max_edits> edits{};
    size_t count = 0;
    bool send = false;
  };
  struct Plan {
    Tile tile;
    std::array<int, 2> costs{};
    bool valid = false;

    uint64_t payload_q8() const {
      const int count_bits = max_edits ? 1 + (tile.count != 0) : 0;
      return 256 * count_bits + costs[0] + costs[1];
    }
  };

  template<bool writing, typename Bit, typename Quote, typename Byte, typename Reference>
  Tile exchange(int prefix, size_t distance, size_t, Bit bit, Quote quote, Byte delta_at, Reference reference) {
    Plan plan;
    auto& tile = plan.tile;
    auto& state = gates[patch_context(prefix, distance)];
    const int chance = state ? state : 192;
    if constexpr (writing) {
      plan = propose(delta_at, reference);
      if (plan.valid) {
        tile.send = quote(width) >= patch_bit_cost(chance, true) + 256 + plan.payload_q8();
      }
    }
    tile.send = bit(chance, tile.send);
    state = patch_adapt(chance, tile.send);
    if (!tile.send) return tile;
    return payload(plan, bit, reference);
  }

  template<typename Byte, typename Reference>
  Plan propose(Byte delta_at, Reference reference) const {
    Plan plan;
    for (size_t k = 0; k < width; ++k) {
      const auto delta = delta_at(k);
      if (!delta) continue;
      if (plan.tile.count == max_edits) return plan;
      if constexpr (max_edits) plan.tile.edits[plan.tile.count++] = {static_cast<uint8_t>(k), delta};
    }
    plan.valid = true;
    plan.costs = patch_cost(plan.tile, reference);
    return plan;
  }

  template<typename Bit, typename Reference>
  Tile payload(const Plan& plan, Bit bit, Reference reference) {
    auto tile = plan.tile;
    tile.send = true;
    if constexpr (max_edits) {
      tile.count = bit(2048, tile.count != 0) ? 1 + bit(2048, tile.count == 2) : 0;
      for (size_t e = 0; e < tile.count; ++e) {
        auto& [index, delta] = tile.edits[e];
        const uint8_t first = tile.edits[0].index;
        if constexpr (coding & 1) {
          const uint8_t start = e ? first + 1 : 0;
          index = start + positions[e ? 1 + first / 8 : 0].exchange(index - start, bit);
        } else {
          index = patch_bypass(bit, index, 5);
        }
        if (index >= width || (e && index <= first)) throw std::runtime_error("invalid patch index");
        if constexpr (coding & 2) {
          delta = residuals[e * 8 + (reference(index) >> 5)].exchange(delta, bit);
        } else {
          delta = patch_bypass(bit, delta, 8);
        }
        if (!delta) throw std::runtime_error("invalid patch difference");
      }
    }
    return tile;
  }

 private:
  std::array<uint16_t, 12> gates{};
  std::array<RangePatchTree<5>, coding & 1 ? 5 : 0> positions{};
  std::array<RangePatchTree<8, 4>, coding & 2 ? 16 : 0> residuals{};

  template<typename Reference>
  std::array<int, 2> patch_cost(const Tile& tile, Reference reference) const {
    if constexpr (!coding) return {int(tile.count) * 5 * 256, int(tile.count) * 8 * 256};
    std::array<int, 2> cost{};
    for (size_t e = 0; e < tile.count; ++e) {
      const auto [index, delta] = tile.edits[e];
      const uint8_t first = tile.edits[0].index;
      if constexpr (coding & 1)
        cost[0] += positions[e ? 1 + first / 8 : 0].cost(index - (e ? first + 1 : 0));
      else
        cost[0] += 5 * 256;
      if constexpr (coding & 2)
        cost[1] += residuals[e * 8 + (reference(index) >> 5)].cost(delta);
      else
        cost[1] += 8 * 256;
    }
    return cost;
  }
};
