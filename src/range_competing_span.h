#pragma once

#include "range_island_span.h"

template<bool reserve_short>
struct RangeCompetingSpan {
  using Short = RangePatchTile<2, 3>;
  using Long = RangeIslandSpan<8>;
  using Tile = typename Long::Tile;
  static constexpr size_t width = Long::width;

  template<bool writing, typename Bit, typename Quote, typename Byte, typename Reference>
  Tile exchange(int prefix, size_t distance, size_t left, Bit bit, Quote quote, Byte delta_at, Reference reference) {
    const auto slot = patch_context(prefix, distance);
    auto& gate = gates[slot];
    auto& route = routes[slot];
    const int p = gate ? gate : 192, q = route ? route : 2048;
    const bool can_short = left >= Short::width;
    typename Short::Plan brief;
    typename Long::Plan wide;
    bool send = false, long_route = false;
    if constexpr (writing) {
      const auto root_cost = patch_bit_cost(p, true);
      const auto short_cost = root_cost + patch_bit_cost(q, false) + 256;
      uint64_t short_saving = 0;
      if (can_short) {
        brief = short_span.propose(delta_at, reference);
        if (brief.valid) short_saving = saving(quote(Short::width), short_cost + brief.payload_q8());
      }
      size_t tail = Short::width;
      uint64_t reserved = 0;
      const auto long_quote = [&](size_t span) {
        if constexpr (reserve_short) {
          for (; tail + Short::width <= span; tail += Short::width) {
            const auto next = short_span.propose([&](size_t k) { return delta_at(tail + k); },
                                                 [&](size_t k) { return reference(tail + k); });
            if (next.valid) reserved += saving(quote(Short::width, tail), short_cost + next.payload_q8());
          }
        }
        return saving(quote(span), reserved);
      };
      wide = long_span.propose(left, root_cost + (can_short ? patch_bit_cost(q, true) : 0),
                               long_quote, delta_at, reference);
      long_route = wide.saving > short_saving;
      send = long_route || short_saving != 0;
    }
    send = bit(p, send);
    gate = patch_adapt(p, send);
    if (!send) return {};
    if (can_short) {
      long_route = bit(q, long_route);
      route = patch_adapt(q, long_route);
    } else {
      long_route = true;
    }
    Tile tile;
    if (long_route) {
      tile = long_span.payload(wide, left, bit, reference);
    } else {
      const auto parsed = short_span.payload(brief, bit, reference);
      tile.span = parsed.span;
      tile.send = parsed.send;
      tile.count = parsed.count;
      for (size_t i = 0; i < parsed.count; ++i) tile.edits[i] = {parsed.edits[i].index, parsed.edits[i].delta};
    }
    return tile;
  }

 private:
  Short short_span;
  Long long_span;
  std::array<uint16_t, 12> gates{}, routes{};

  static uint64_t saving(uint64_t value, uint64_t cost) {
    return value > cost ? value - cost : 0;
  }

};
