#pragma once

#include "range_probability_cost.h"

#include <array>
#include <cstddef>
#include <cstdint>

template<int Mode>
struct RangeSpanContest {
  static_assert(8 <= Mode && Mode <= 10);
  struct Quote { int loss = 0; int seen = 0; };
  std::array<Quote, 32> quotes{};
  size_t start = 0, distance = 0, copied = 0;
  int prefix_length = 0, context = 0, raw_loss = 0, span_loss = 0;
  bool active = false, sample = false, send_span = false, fresh = false;

  void begin(size_t index, size_t offset, int prefix, size_t age) {
    start = index;
    distance = offset;
    prefix_length = prefix;
    fresh = age == 0;
    const int age_band = (age > 0) + (age >= 4) + (age >= 16);
    const int prefix_band = (prefix >= 16) + (prefix >= 32) + (prefix >= 64);
    context = age_band + 4 * prefix_band + 16 * (offset >= 4096);
    const auto& quote = quotes[context];
    const auto key = static_cast<uint32_t>(index);
    const auto h = (key ^ (key >> 16)) * 0x7feb352dU;
    sample = quote.seen < 4 || (h >> 27) == 0;
    send_span = quote.seen >= 4 && quote.loss < 0;
    if constexpr (Mode >= 9) {
      const auto& sibling = quotes[context ^ 16];
      if (sibling.seen >= 4) {
        if constexpr (Mode == 9) {
          if (quote.seen < 4) send_span = sibling.loss < 0;
        } else {
          const int own_cost = quote.seen < 4 ? quote.loss : quote.seen * quote.loss;
          send_span = own_cost + 4 * sibling.loss < 0;
        }
      }
    }
    active = true;
    copied = raw_loss = span_loss = 0;
  }

  void literal_event(uint32_t mass, bool hit) {
    raw_loss += range_mass_cost_q8(hit ? mass : (1U << 24) - mass);
  }

  int length_bit(int chance, int bit) {
    if (sample) span_loss += range_mass_cost_q8(static_cast<uint32_t>(bit ? chance : 4096 - chance) << 12);
    return bit;
  }

  void finish() {
    if (sample) {
      auto& quote = quotes[context];
      const int delta = span_loss - raw_loss;
      if (quote.seen < 4) {
        quote.loss += delta;
        if (++quote.seen == 4) quote.loss /= 4;
      } else {
        quote.loss += (delta - quote.loss) / 8;
        if constexpr (Mode == 10) if (quote.seen < 16) ++quote.seen;
      }
    }
    active = false;
  }
};
