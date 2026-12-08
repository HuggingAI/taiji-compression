#pragma once

#include "range_state.h"

#include <memory>
#include <span>

inline constexpr std::array<uint8_t, 5> range_frame_tag() {
  return {'T', 'J', 'Y', 5, 1};
}

template<bool writing = true>
std::vector<uint8_t> exchange_range_state(RangeState& state, std::span<const uint8_t> bytes) {
  const auto exchange = [&] {
    return state.exchange<writing>(bytes.data(), bytes.size());
  };
  if constexpr (writing) {
    RangeTicketQuote prices(bytes.size());
    {
      auto shadow = std::make_unique<RangeState>();
      if (state.suffixes) shadow->suffixes = std::make_unique<SuffixProbabilities>();
      shadow->match_old = -1;
      shadow->copy_ticket.study = &prices;
      shadow->exchange<true>(bytes.data(), bytes.size());
    }
    state.copy_ticket.prices = &prices;
    auto result = exchange();
    state.copy_ticket.prices = nullptr;
    return result;
  }
  return exchange();
}

template<bool writing = true>
std::vector<uint8_t> exchange_range_bytes(std::span<const uint8_t> bytes, bool extended = false) {
  auto state = std::make_unique<RangeState>();
  if (extended) state->suffixes = std::make_unique<SuffixProbabilities>();
  state->match_old = -1;
  return exchange_range_state<writing>(*state, bytes);
}
