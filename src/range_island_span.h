#pragma once

#include "range_patch_tile.h"

template<int edit_limit>
struct RangeIslandSpan {
  static_assert(edit_limit == 0 || edit_limit == 2 || edit_limit == 8);
  static constexpr size_t width = history_span_widths.front();

  struct Edit { uint8_t index, delta; };
  struct Tile {
    std::array<Edit, edit_limit> edits{};
    size_t count = 0, span = 0;
    bool send = false;
  };
  struct Run { uint8_t start = 0, count = 0; };
  struct Plan {
    Tile tile;
    std::array<Run, 2> runs{};
    size_t run_count = 0, chosen = 0;
    uint64_t saving = 0;
  };

  template<bool writing, typename Bit, typename Quote, typename Byte, typename Reference>
  Tile exchange(int prefix, size_t distance, size_t left, Bit bit, Quote quote, Byte delta_at, Reference reference) {
    Plan plan;
    auto& state = gates[patch_context(prefix, distance)];
    const int chance = state ? state : 192;
    if constexpr (writing) {
      plan = propose(left, patch_bit_cost(chance, true), quote, delta_at, reference);
    }
    const bool send = bit(chance, plan.tile.send);
    state = patch_adapt(chance, send);
    if (!send) return {};
    return payload(plan, left, bit, reference);
  }

  template<typename Bit, typename Reference>
  Tile payload(const Plan& plan, size_t left, Bit bit, Reference reference) {
    auto tile = plan.tile;
    tile.send = true;
    size_t run_count = plan.run_count;
    const auto chosen = patch_bypass(bit, plan.chosen, 3);
    tile.span = history_span_widths[chosen];
    if (tile.span > left) throw std::runtime_error("history span exceeds input");
    if constexpr (edit_limit != 0) {
      run_count = bit(2048, run_count != 0) ? 1 + bit(2048, run_count == 2) : 0;
      size_t e = 0, end = 0;
      for (size_t j = 0; j < run_count; ++j) {
        const auto start = patch_bypass(bit, plan.runs[j].start, std::bit_width(tile.span - 1));
        const size_t count = 1 + patch_bypass(bit, plan.runs[j].count - 1, 3);
        if ((j && start <= end) || start + count > tile.span || e + count > edit_limit)
          throw std::runtime_error("invalid literal island");
        end = start + count;
        for (size_t k = start; k < end; ++k, ++e) {
          uint8_t delta = residuals[e * 8 + (reference(k) >> 5)].exchange(tile.edits[e].delta, bit);
          if (!delta) throw std::runtime_error("invalid island difference");
          tile.edits[e] = {static_cast<uint8_t>(k), delta};
        }
      }
      tile.count = e;
    }
    return tile;
  }

  template<int edit_filter = 0, typename Quote, typename Byte, typename Reference>
  Plan propose(size_t left, uint64_t flag, Quote quote, Byte delta_at, Reference reference, size_t minimum = width) const {
    static_assert(0 <= edit_filter && edit_filter <= 2);
    Plan best, test;
    size_t k = 0, residual_q8 = 0;
    for (size_t w = 0; w < history_span_widths.size(); ++w) {
      const auto span = history_span_widths[w];
      if (span > left) break;
      for (; k < span; ++k) {
        if constexpr (requires { delta_at.next(k, span); }) {
          k = delta_at.next(k, span);
          if (k == span) break;
        }
        const auto delta = delta_at(k);
        if (!delta) continue;
        if (test.tile.count == edit_limit) break;
        if constexpr (edit_limit != 0) {
          if (!test.run_count || test.runs[test.run_count - 1].start + test.runs[test.run_count - 1].count != k) {
            if (test.run_count == test.runs.size()) break;
            test.runs[test.run_count++] = {static_cast<uint8_t>(k), 0};
          }
          ++test.runs[test.run_count - 1].count;
          const auto e = test.tile.count++;
          test.tile.edits[e] = {static_cast<uint8_t>(k), delta};
          residual_q8 += residuals[e * 8 + (reference(k) >> 5)].cost(delta);
        }
      }
      if (k < span) break;
      if (span < minimum) continue;
      if constexpr (edit_filter == 1) {
        if (test.tile.count) break;
      }
      if constexpr (edit_filter == 2) {
        if (!test.tile.count) continue;
      }
      const size_t header = 256 * test.run_count * (std::bit_width(span - 1) + 3);
      const size_t count_bits = edit_limit ? 1 + (test.run_count != 0) : 0;
      const size_t cost = flag + 256 * (4 + count_bits) + header + residual_q8;
      const auto old = quote(span);
      if (old <= cost || old - cost <= best.saving) continue;
      test.saving = old - cost;
      test.tile.send = true;
      test.chosen = w;
      best = test;
    }
    return best;
  }

 private:
  std::array<uint16_t, 12> gates{};
  std::array<RangePatchTree<8, 4>, edit_limit * 8> residuals{};
};
