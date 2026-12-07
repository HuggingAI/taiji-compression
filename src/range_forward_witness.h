#pragma once

#include "range_island_span.h"
#include "record_wire.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <memory>

template<size_t proof = 16>
class RangeSeedIndex {
 public:
  static_assert(proof == 16 || proof == 64);
  static constexpr size_t window = 1U << 20, admission = 16;

  void refresh(const uint8_t* input, size_t end) {
    for (; fed + admission <= end; ++fed) {
      auto& head = heads[slot(input + fed)];
      previous[fed & (window - 1)] = head;
      head = fed + 1;
    }
  }

  template<typename Visit>
  size_t search(const uint8_t* input, size_t at, size_t seed, size_t budget, Visit visit) const {
    const auto* expected = input + at + seed;
    const auto minimum = (at > window ? at - window : 0) + seed;
    auto entry = heads[slot(expected)];
    const auto initial_budget = budget;
    for (; entry && budget; --budget) {
      const size_t p = entry - 1;
      if (p < minimum) break;
      entry = previous[p & (window - 1)];
      if (std::memcmp(input + p, expected, proof) == 0 && visit(at + seed - p))
        return initial_budget - budget + 1;
    }
    return initial_budget - budget;
  }

 private:
  static constexpr uint32_t buckets = 1U << 18;
  std::array<uint32_t, buckets> heads{};
  std::array<uint32_t, window> previous{};
  size_t fed = 0;

  static size_t slot(const uint8_t* seed) {
    uint64_t key = read_value(seed, 5) ^ std::rotl(read_value(seed + 8, 5), 27);
    if constexpr (proof == 64)
      key ^= std::rotl(read_value(seed + 24, 5), 13) ^
             std::rotl(read_value(seed + 40, 5), 39) ^ std::rotl(read_value(seed + 56, 5), 51);
    return (key * 0x9e3779b97f4a7c15ULL) >> 46;
  }
};

template<size_t equal_prefix = 0>
struct RangeWordDelta {
  static_assert(equal_prefix == 0 || equal_prefix == 16 || equal_prefix == 64);

  const uint8_t *target, *source;

  uint8_t operator()(size_t k) const { return target[k] ^ source[k]; }

  size_t next(size_t k, size_t limit) const {
    if constexpr (equal_prefix) k = std::min(limit, std::max(k, equal_prefix));
    for (; limit - k >= 8; k += 8) {
      const auto diff = read_value(target + k, 5) ^ read_value(source + k, 5);
      if (diff) return k + std::countr_zero(diff) / 8;
    }
    while (k < limit && !(*this)(k)) ++k;
    return k;
  }

  bool fits64() const {
    constexpr uint64_t low = 0x7f7f7f7f7f7f7f7fULL, high = 0x8080808080808080ULL;
    unsigned bytes = 0, islands = 0;
    uint64_t carry = 0;
    for (size_t k = equal_prefix; k < 64; k += 8) {
      const auto diff = read_value(target + k, 5) ^ read_value(source + k, 5);
      const auto missing = (((diff & low) + low) | diff) & high;
      bytes += std::popcount(missing);
      islands += std::popcount(missing & ~((missing << 8) | carry));
      if (bytes > 8 || islands > 2) return false;
      carry = (missing >> 56) & 128;
    }
    return true;
  }
};

template<int seed_count, int fast = 0, int budget = 48, int edit_filter = 0, size_t proof = 16>
struct RangeForwardWitness {
  static_assert(seed_count == 1 || seed_count == 3);
  static_assert(0 <= fast && fast <= 3 && (fast != 3 || seed_count == 1));
  static_assert(budget == 0 || budget == 8 || budget == 16 || budget == 24 || budget == 48);
  static_assert(seed_count == 1 || budget == 48);
  static_assert(edit_filter != 3 || (fast == 3 && seed_count == 1));
  static_assert(proof == 16 || (proof == 64 && edit_filter == 3));
  static constexpr size_t max_nodes = budget ? budget : 16;
  static constexpr size_t width = 64;
  using Span = RangeIslandSpan<8>;

  struct Restore {
    typename Span::Tile tile;
    size_t distance = 0;
  };

  bool offer_at(size_t at) const {
    if constexpr (budget != 0) return true;
    const uint32_t h = static_cast<uint32_t>(at >> 2) * 0x9e3779b9U;
    return at < warm_until || (at & 3) == (h >> 30);
  }

  template<bool writing, typename Bit, typename Quote, typename Reference>
  Restore exchange(int guess, uint32_t history, const uint8_t* input, size_t at, size_t left,
                   Bit bit, Quote quote, Reference reference_byte) {
    auto& state = gates[(guess < 0 ? 8 : 0) + (history & 7)];
    const int chance = state ? state : 128;
    typename Span::Plan best;
    size_t distance = 0;
    if constexpr (writing) {
      const auto price = patch_bit_cost(chance, true) + 20 * 256;
      const auto explore = [&] {
        if (!index) index = std::make_unique<RangeSeedIndex<proof>>();
        index->refresh(input, at);
        std::array<size_t, max_nodes> seen{};
        size_t seen_count = 0;
        std::array<uint64_t, history_span_widths.size()> bids;
        bids.fill(UINT64_MAX);
        const auto max_width = std::upper_bound(history_span_widths.begin(), history_span_widths.end(), left);
        const auto bid = [&](size_t i) {
          auto& value = bids[i];
          if (value == UINT64_MAX) value = quote(history_span_widths[i]);
          return value;
        };
        const auto visit = [&](size_t offset) {
          if constexpr (fast != 3) {
            const auto end = seen.begin() + seen_count;
            if (std::find(seen.begin(), end, offset) != end) return false;
            seen[seen_count++] = offset;
          }
          const RangeWordDelta<fast == 3 ? proof : 0> diff{input + at, input + at - offset};
          if constexpr (edit_filter == 3) {
            const auto end = diff.next(0, *std::prev(max_width));
            if constexpr (proof < width) if (end < width) return false;
            auto chosen = std::prev(std::upper_bound(history_span_widths.begin(), max_width, end));
            auto i = chosen - history_span_widths.begin();
            const auto quoted = bid(i), cost = price + 5 * 256;
            if (quoted <= cost || quoted - cost <= best.saving) return false;
            while (chosen != history_span_widths.begin() && *(chosen - 1) >= width && bid(i - 1) == quoted) {
              --chosen;
              --i;
            }
            best.chosen = i;
            best.saving = quoted - cost;
            distance = offset;
            return quoted == bid((max_width - history_span_widths.begin()) - 1);
          } else {
            if constexpr (fast >= 2) if (!diff.fits64()) return false;
            const auto ref = [&](size_t k) { return reference_byte(k, offset); };
            const auto plan = [&] {
              if constexpr (fast) return span.template propose<edit_filter>(left, price, quote, diff, ref, width);
              else return span.template propose<edit_filter>(left, price, quote, [&](size_t k) { return diff(k); }, ref, width);
            }();
            if (plan.saving > best.saving || (plan.saving && plan.saving == best.saving && offset < distance)) {
              best = plan;
              distance = offset;
            }
            return false;
          }
        };
        for (int seed = 0; seed < seed_count; ++seed) {
          const auto visits = index->search(input, at, seed * 24, max_nodes / seed_count, visit);
          (void)visits;
        }
      };
      if constexpr (fast) {
        const auto limit = *std::prev(std::upper_bound(history_span_widths.begin(), history_span_widths.end(), left));
        const bool fits = quote(limit) > price + 5 * 256;
        if (fits) explore();
      } else {
        explore();
      }
    }
    const bool accepted = bit(chance, best.saving != 0);
    state = patch_adapt(chance, accepted);
    if (!accepted) return {};
    const size_t id = distance ? distance - 1 : 0;
    const size_t high = patch_bypass(bit, id >> 16, 4);
    const size_t mid = patch_bypass(bit, id >> 8, 8);
    const size_t low = patch_bypass(bit, id, 8);
    distance = ((high << 16) | (mid << 8) | low) + 1;
    if (distance > at) throw std::runtime_error("invalid witness distance");
    auto tile = span.payload(best, left, bit, [&](size_t k) { return reference_byte(k, distance); });
    if (tile.span < width) throw std::runtime_error("invalid witness span");
    if constexpr (budget == 0) warm_until = at + tile.span + 256;
    return {tile, distance};
  }

 private:
  Span span;
  std::array<uint16_t, 16> gates{};
  std::unique_ptr<RangeSeedIndex<proof>> index;
  size_t warm_until = 0;
};
